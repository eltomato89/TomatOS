/* TomatOS - what the kernel knows, and changing what it does
*  Desc: kinfo(), kctl() and icmp_echo(), as abi.h describes them.
*
*  Until v0.9 the kernel shell printed all of this itself: "ps" walked the
*  task table, "lspci" the PCI list, "ifconfig" the interface, each with its
*  own columns and its own padding. Those commands are programs in /BIN now
*  (docs/commands.md), and this file is how they ask. It knows nothing about
*  columns: it copies one record out of a table some subsystem keeps, and
*  the program decides what to make of it.
*
*  ONE RECORD PER CALL. A list is walked by index until the call answers
*  -TOS_ENOENT. One call that filled a whole array would need a buffer as
*  large as the longest list, and a limit on the list that the ABI would
*  then carry forever. Walking costs a system call per row, which for
*  sixty-four tasks is nothing anybody will measure. The price is that a
*  list is not a snapshot -- a task may end between two calls, and the walk
*  then sees one less -- and no program here depends on more.
*
*  EVERY RECORD IS BUILT ON THE STACK, in one buffer of TOS_KINFO_MAX bytes
*  that sys_kinfo() owns and the fillers write into. One buffer for every
*  kind rather than a local per kind, so the frame is the same 256 bytes
*  whichever kind is asked for and stays well inside the 768 the build
*  allows. A record that outgrows the buffer is a compile error, not a
*  stack overflow: see KINFO_FITS.
*
*  AT MOST len BYTES ARE COPIED, so a program built against a shorter record
*  keeps working after one has grown at its end.
*
*  kctl() changes the network (netcfg.c has the how) and restarts the
*  machine; icmp_echo() is one ping, the shell's old "ping" without the
*  printing.
*
*  The settings half -- kinfo(SYSTEM) and the kctl ops from TOS_KC_HOSTNAME
*  up -- belongs to config.c and is handed there as kernel memory, so that
*  the copying across the user boundary stays in this file and config.c
*  never touches a user pointer.
*/
#include <system.h>
#include <string.h>
#include <sysimpl.h>
#include <uaccess.h>
#include <config.h>
#include <mm.h>
#include <vmm.h>
#include <proc.h>
#include <pci.h>
#include <usb.h>
#include <uhci.h>
#include <net.h>
#include <netdev.h>
#include <netcfg.h>
#include <dhcp.h>
#include <dns.h>
#include <tcp.h>
#include <mouse.h>
#include <blockdev.h>
#include <ramdisk.h>
#include <fat.h>
#include <syscall.h>
#include <syswin.h>
#include <multiboot.h>
#include <tomatos/abi.h>

#define KINFO_FITS(t) typedef char kinfo_fits_##t[(sizeof(t) <= TOS_KINFO_MAX) ? 1 : -1]

KINFO_FITS(tos_ki_task);
KINFO_FITS(tos_ki_mem);
KINFO_FITS(tos_ki_block);
KINFO_FITS(tos_ki_pci);
KINFO_FITS(tos_ki_usb_hc);
KINFO_FITS(tos_ki_usb_dev);
KINFO_FITS(tos_ki_netif);
KINFO_FITS(tos_ki_netstat);
KINFO_FITS(tos_ki_arp);
KINFO_FITS(tos_ki_tcp);
KINFO_FITS(tos_ki_dns);
KINFO_FITS(tos_ki_dhcp);
KINFO_FITS(tos_ki_mouse);
KINFO_FITS(tos_ki_fb);
KINFO_FITS(tos_ki_system);

/* kernel.c keeps what the boot loader said about the screen; there is no
*  framebuffer.h, so a user declares what it needs (see kernel.c). */
extern uint32_t fb_base(void);
extern uint32_t fb_pitch_bytes(void);
extern uint32_t fb_pixel_width(void);
extern uint32_t fb_pixel_height(void);
extern uint32_t fb_bits_per_pixel(void);
extern uint32_t fb_kind(void);

/* The linker's idea of where the kernel starts and ends, .bss included. */
extern char kernel_start[];
extern char kernel_end[];

/* A USB host controller on PCI is class 0x0C, subclass 0x03; the
*  programming interface says which of the four kinds, and 0xFE is a device
*  rather than a controller. */
#define KI_PCI_SERIAL      0x0C
#define KI_PCI_USB         0x03
#define KI_USB_UHCI        0x00
#define KI_USB_OHCI        0x10
#define KI_USB_EHCI        0x20
#define KI_USB_XHCI        0x30
#define KI_USB_DEVICE      0xFE

/* What a lease of "forever" looks like on the wire. */
#define KI_LEASE_FOREVER   0xFFFFFFFFUL

/* What every Ethernet this kernel drives carries. */
#define KI_ETH_MTU         1500

/* icmp_echo(): the limits abi.h states, and the ARP schedule the shell's
*  ping had. The first packet to an address nobody has talked to yet cannot
*  go out -- ip_send() needs the MAC, the cache is cold, so all it can do is
*  put a query on the wire and fail. Retrying IS how resolution works: the
*  answer comes back in an interrupt while this task sleeps. Fifty attempts
*  20 ms apart give the other end a second. */
#define ICMP_TIMEOUT_MAX   10000
#define ICMP_ARP_TRIES     50
#define ICMP_ARP_WAIT      20
#define ICMP_POLL          10   /* ms one wait for the mailbox may last */

/* Copies a string into a fixed field, cut short if need be and always
*  terminated; the rest of the field is zero, so no kernel stack leaks out
*  through the tail of a name. */
static void ki_text(char *dst, int size, const char *src)
{
	int i;

	i = 0;
	if (src != 0)
		for (; i < size - 1 && src[i] != '\0'; i++) dst[i] = src[i];
	for (; i < size; i++) dst[i] = '\0';
}

/* ---------------------------------------------------------------------- */
/* Tasks and memory                                                        */
/* ---------------------------------------------------------------------- */

/* The index-th slot that holds a task. Slots are walked in order, so the
*  list comes out by pid. */
static int ki_task(uint32_t index, tos_ki_task *t)
{
	proc *p;
	uint32_t n;
	int slot;

	n = 0;
	for (slot = 0; slot < MAX_TASKS; slot++)
	{
		if (taskmgr_task_state(slot) == TASK_STATE_NULL) continue;
		if (n++ == index) break;
	}
	if (slot >= MAX_TASKS) return -TOS_ENOENT;

	t->pid = slot;
	p = proc_of(slot);
	if (p != 0 && p->parent >= 0) t->ppid = p->parent;

	switch (taskmgr_task_state(slot))
	{
	case TASK_STATE_RUNNING:
		t->state = (slot == taskmgr_get_currpid()) ? TOS_KI_TASK_RUNNING
		                                           : TOS_KI_TASK_READY;
		break;
	case TASK_STATE_BLOCKED:   t->state = TOS_KI_TASK_BLOCKED;   break;
	case TASK_STATE_SUSPENDED: t->state = TOS_KI_TASK_SUSPENDED; break;
	default:                   t->state = TOS_KI_TASK_ZOMBIE;    break;
	}

	t->priority = (uint32_t)taskmgr_task_priority(slot);
	t->cpu_ms = taskmgr_task_cpu_ms(slot);

	/* What the task's own space maps below the direct mapping's end: its
	*  image, heap and stack. The framebuffer the desktop maps lies above
	*  RAM and is not memory it holds. A kernel task has no space and
	*  lives on the kernel heap, which kinfo(MEM) reports as a whole. */
	if (taskmgr_task_is_user(slot)) t->flags |= TOS_KI_TASK_USER;
	if (syswin_has_window(slot) || syscall_fb_owner() == slot)
		t->flags |= TOS_KI_TASK_WINDOW;
	t->mem_kib = taskmgr_task_space_frames(slot, DIRECT_MAP_LIMIT) * 4;
	ki_text(t->name, (int)sizeof(t->name), taskmgr_task_name(slot));
	return (int)sizeof(*t);
}

static int ki_mem(tos_ki_mem *m)
{
	m->total_kib   = pmm_total_frames() * 4;
	m->free_kib    = pmm_free_frames_count() * 4;
	m->kernel_kib  = (uint32_t)(kernel_end - kernel_start) / 1024;
	m->heap_total  = heap_total();
	m->heap_used   = heap_used();
	m->ramdisk_kib = rd_loaded_bytes() / 1024;
	m->overlay_kib = rd_overlay_bytes() / 1024;
	return (int)sizeof(*m);
}

/* ---------------------------------------------------------------------- */
/* Disks                                                                   */
/* ---------------------------------------------------------------------- */

/* The index-th block device that is there, named the way the boot lines
*  name them: hd0..hd3 by ATA position, usb0.. for what registered after,
*  ram0 for the boot RAM disk. */
static int ki_block(uint32_t index, tos_ki_block *b)
{
	uint32_t n;
	int dev;

	n = 0;
	for (dev = 0; dev < BLK_MAX_DEVICES; dev++)
	{
		if (!blk_present(dev)) continue;
		if (n++ == index) break;
	}
	if (dev >= BLK_MAX_DEVICES) return -TOS_ENOENT;

	b->dev = (uint32_t)dev;
	b->sectors = blk_sectors(dev);
	if (dev == fat_device()) b->flags |= TOS_KI_BLK_MOUNTED;

	if (dev == BLK_RAM)
	{
		b->flags |= TOS_KI_BLK_RAM;
		ki_text(b->name, (int)sizeof(b->name), "ram0");
	}
	else if (dev >= BLK_REMOVABLE_FIRST)
	{
		b->flags |= TOS_KI_BLK_REMOVABLE;
		ki_text(b->name, (int)sizeof(b->name), "usb0");
		b->name[3] = (char)('0' + dev - BLK_REMOVABLE_FIRST);
	}
	else
	{
		ki_text(b->name, (int)sizeof(b->name), "hd0");
		b->name[2] = (char)('0' + dev - BLK_ATA_FIRST);
	}

	ki_text(b->model, (int)sizeof(b->model), blk_describe(dev));
	return (int)sizeof(*b);
}

/* ---------------------------------------------------------------------- */
/* Buses                                                                   */
/* ---------------------------------------------------------------------- */

static int ki_pci(uint32_t index, tos_ki_pci *r)
{
	const pci_device *d;
	int i;

	if (index >= (uint32_t)pci_count()) return -TOS_ENOENT;
	d = pci_get((int)index);
	if (d == 0) return -TOS_ENOENT;

	r->bus = d->bus;
	r->dev = d->slot;
	r->func = d->func;
	r->irq = d->irq;
	r->vendor = d->vendor;
	r->device = d->device;
	r->class_code = d->class_code;
	r->subclass = d->subclass;
	r->prog_if = d->prog_if;
	/* Not kept by the enumeration: the low byte of the class register. */
	r->revision = (uint8_t)(pci_read32(d->bus, d->slot, d->func, 0x08) & 0xFF);
	for (i = 0; i < 6; i++) r->bar[i] = d->bar[i];
	return (int)sizeof(*r);
}

static int ki_is_usb_hc(const pci_device *d)
{
	return d != 0 && d->class_code == KI_PCI_SERIAL
	       && d->subclass == KI_PCI_USB && d->prog_if != KI_USB_DEVICE;
}

/* The index-th USB host controller on PCI, of any kind. Only UHCI is
*  driven, by uhci.c, which takes the controllers in PCI order -- so the
*  k-th UHCI controller here is the k-th it drives, as long as it drives
*  that many. Root ports are known only for UHCI, which has two. */
static int ki_usb_hc(uint32_t index, tos_ki_usb_hc *h)
{
	const pci_device *d;
	uint32_t n;
	int uhci;
	int i;

	n = 0;
	uhci = 0;
	d = 0;
	for (i = 0; i < pci_count(); i++)
	{
		d = pci_get(i);
		if (!ki_is_usb_hc(d)) continue;
		if (n++ == index) break;
		if (d->prog_if == KI_USB_UHCI) uhci++;
	}
	if (i >= pci_count()) return -TOS_ENOENT;

	switch (d->prog_if)
	{
	case KI_USB_UHCI:
		h->type = TOS_KI_USB_UHCI;
		h->driven = (uhci < uhci_controllers()) ? 1 : 0;
		h->ports = 2;
		h->base = d->bar[4] & ~3u;
		break;
	case KI_USB_OHCI: h->type = TOS_KI_USB_OHCI; break;
	case KI_USB_EHCI: h->type = TOS_KI_USB_EHCI; break;
	case KI_USB_XHCI: h->type = TOS_KI_USB_XHCI; break;
	default:          break;
	}
	if (h->base == 0) h->base = d->bar[0] & ~0xFu;

	h->bus = d->bus;
	h->dev = d->slot;
	h->func = d->func;
	return (int)sizeof(*h);
}

/* The index-th device the USB core enumerated. Its controller is named by
*  its place in the TOS_KI_USB_HC list: root ports are numbered flat across
*  the UHCI controllers, two each, so port / 2 is the n-th UHCI one. */
static int ki_usb_dev(uint32_t index, tos_ki_usb_dev *u)
{
	const usb_device *d;
	const pci_device *p;
	int want;
	int seen;
	int hc;
	int i;

	if (index >= (uint32_t)usb_device_count()) return -TOS_ENOENT;
	d = usb_device_get((int)index);
	if (d == 0) return -TOS_ENOENT;

	want = d->port / 2;
	seen = 0;
	hc = 0;
	for (i = 0; i < pci_count(); i++)
	{
		p = pci_get(i);
		if (!ki_is_usb_hc(p)) continue;
		if (p->prog_if == KI_USB_UHCI && seen++ == want) break;
		hc++;
	}

	u->hc = (uint32_t)hc;
	u->port = (uint32_t)d->port;
	u->address = d->address;
	u->vendor = d->vendor;
	u->product = d->product;
	u->class_code = d->iface_class;
	u->subclass = d->iface_subclass;
	u->protocol = d->iface_protocol;
	switch (d->speed)
	{
	case USB_SPEED_LOW:  u->speed = 1; break;
	case USB_SPEED_FULL: u->speed = 0; break;
	default:             u->speed = 2; break;
	}
	ki_text(u->driver, (int)sizeof(u->driver), d->driver);
	return (int)sizeof(*u);
}

/* ---------------------------------------------------------------------- */
/* The network                                                             */
/* ---------------------------------------------------------------------- */

static int ki_netif(uint32_t index, tos_ki_netif *n)
{
	const uint8_t *mac;
	int i;

	if (index != 0 || !netdev_present()) return -TOS_ENOENT;

	ki_text(n->name, (int)sizeof(n->name), "eth0");
	ki_text(n->card, (int)sizeof(n->card), netdev_name());
	mac = netdev_mac();
	if (mac != 0)
		for (i = 0; i < 6; i++) n->mac[i] = mac[i];

	n->flags = TOS_NET_CARD;
	if (net_up()) n->flags |= TOS_NET_UP;
	if (net_ip() != 0) n->flags |= TOS_NET_ADDRESS;
	if (netcfg_mode() == TOS_KI_NET_DHCP && dhcp_state() == DHCP_STATE_BOUND)
		n->flags |= TOS_NET_DHCP;

	n->ip = net_ip();
	n->mask = net_netmask();
	n->gateway = net_gateway();
	n->dns = dns_server();
	n->config = (uint32_t)netcfg_mode();
	n->mtu = KI_ETH_MTU;
	n->rx_packets = net_rx_packets();
	n->tx_packets = net_tx_packets();
	n->rx_dropped = net_rx_overrun() + net_rx_dropped();
	return (int)sizeof(*n);
}

/* The counters the stack keeps. Those it does not keep -- ICMP and ARP on
*  their own, resets -- stay 0, and netstat prints them as they are. */
static int ki_netstat(tos_ki_netstat *s)
{
	s->ip_in = net_rx_packets();
	s->ip_out = net_tx_packets();
	s->ip_dropped = net_rx_dropped();
	s->udp_in = udp_rx_packets();
	s->udp_out = udp_tx_packets();
	s->tcp_in = tcp_segments_received();
	s->tcp_out = tcp_segments_sent();
	return (int)sizeof(*s);
}

static int ki_arp(uint32_t index, tos_ki_arp *a)
{
	uint8_t mac[ETH_ALEN];
	uint32_t ip;
	int i;

	if (index >= (uint32_t)arp_cache_entries()) return -TOS_ENOENT;
	if (arp_cache_get((int)index, &ip, mac) != 0) return -TOS_ENOENT;

	a->ip = ip;
	for (i = 0; i < 6; i++) a->mac[i] = mac[i];
	a->flags = 1;
	return (int)sizeof(*a);
}

/* tcp.c's states in RFC 793's numbering, which is what the ABI promises:
*  1 CLOSED, 2 LISTEN, 3 SYN-SENT, 4 SYN-RECEIVED, 5 ESTABLISHED,
*  6 FIN-WAIT-1, 7 FIN-WAIT-2, 8 CLOSE-WAIT, 9 CLOSING, 10 LAST-ACK,
*  11 TIME-WAIT. */
static uint32_t ki_tcp_state(int state)
{
	switch (state)
	{
	case TCP_LISTEN:      return 2;
	case TCP_SYN_SENT:    return 3;
	case TCP_SYN_RECEIVED: return 4;
	case TCP_ESTABLISHED: return 5;
	case TCP_FIN_WAIT_1:  return 6;
	case TCP_FIN_WAIT_2:  return 7;
	case TCP_CLOSE_WAIT:  return 8;
	case TCP_CLOSING:     return 9;
	case TCP_LAST_ACK:    return 10;
	case TCP_TIME_WAIT:   return 11;
	default:              return 1;
	}
}

static int ki_tcp(uint32_t index, tos_ki_tcp *t)
{
	uint32_t peer;
	uint32_t readable;
	uint16_t peer_port;
	uint16_t local_port;
	int handle;
	int state;

	if (index >= (uint32_t)tcp_conn_count()) return -TOS_ENOENT;
	if (tcp_conn_get((int)index, &handle, &peer, &peer_port, &local_port,
	                 &state, 0, 0) != 0)
		return -TOS_ENOENT;

	readable = 0;
	tcp_conn_info(handle, &readable, 0, 0);

	t->local_ip = net_ip();
	t->remote_ip = peer;
	t->local_port = local_port;
	t->remote_port = peer_port;
	t->state = ki_tcp_state(state);
	t->rx_queued = readable;
	return (int)sizeof(*t);
}

static int ki_dns(uint32_t index, tos_ki_dns *d)
{
	uint32_t ip;
	uint32_t ttl;

	if (index >= (uint32_t)dns_cache_entries()) return -TOS_ENOENT;
	if (dns_cache_get((int)index, d->name, (uint32_t)sizeof(d->name),
	                  &ip, &ttl) != 0)
		return -TOS_ENOENT;

	d->addr = ip;
	d->ttl_s = ttl;
	return (int)sizeof(*d);
}

static int ki_dhcp(tos_ki_dhcp *d)
{
	uint32_t expires;
	uint32_t now;

	switch (dhcp_state())
	{
	case DHCP_STATE_DISCOVER:
	case DHCP_STATE_REQUEST: d->state = TOS_KI_DHCP_ASKING; break;
	case DHCP_STATE_BOUND:   d->state = TOS_KI_DHCP_BOUND;  break;
	case DHCP_STATE_FAILED:  d->state = TOS_KI_DHCP_FAILED; break;
	default:                 d->state = TOS_KI_DHCP_OFF;    break;
	}

	d->server = dhcp_server();
	if (d->state == TOS_KI_DHCP_BOUND) d->ip = net_ip();
	d->lease_s = dhcp_lease_seconds();

	if (d->lease_s == (uint32_t)KI_LEASE_FOREVER)
	{
		d->remaining_s = d->lease_s;
	}
	else if (d->lease_s != 0)
	{
		expires = dhcp_lease_expires();
		now = (uint32_t)timer_get_ticks();
		if ((int32_t)(expires - now) > 0) d->remaining_s = (expires - now) / 1000;
	}
	return (int)sizeof(*d);
}

/* ---------------------------------------------------------------------- */
/* The pointer and the screen                                              */
/* ---------------------------------------------------------------------- */

static int ki_mouse(tos_ki_mouse *m)
{
	m->x = mouse_x();
	m->y = mouse_y();
	m->buttons = (uint32_t)mouse_buttons();
	if (mouse_present()) m->sources |= TOS_KI_MOUSE_PS2;
	if (usbhid_moves() != 0) m->sources |= TOS_KI_MOUSE_USB;
	m->events = mouse_packets();
	return (int)sizeof(*m);
}

static int ki_fb(tos_ki_fb *f)
{
	int owner;

	if (fb_kind() != MULTIBOOT_FRAMEBUFFER_EGA_TEXT && fb_base() != 0)
	{
		f->w = fb_pixel_width();
		f->h = fb_pixel_height();
		f->pitch = fb_pitch_bytes();
		f->bpp = fb_bits_per_pixel();
		f->phys = fb_base();
	}
	owner = syscall_fb_owner();
	f->owner = (owner > 0) ? owner : 0;
	return (int)sizeof(*f);
}

static int ki_system(tos_ki_system *s)
{
	int rc;

	rc = config_kinfo_system(s);
	return (rc < 0) ? rc : (int)sizeof(*s);
}

/* ---------------------------------------------------------------------- */
/* kinfo()                                                                 */
/* ---------------------------------------------------------------------- */

/* One record of kind into rec, which holds TOS_KINFO_MAX bytes and has been
*  zeroed. Returns its size or a negative error. A kind with a single
*  record answers index 0 only. */
static int ki_fill(uint32_t kind, uint32_t index, void *rec)
{
	switch (kind)
	{
	case TOS_KI_MEM: case TOS_KI_NETSTAT: case TOS_KI_DHCP:
	case TOS_KI_MOUSE: case TOS_KI_FB: case TOS_KI_SYSTEM:
		if (index != 0) return -TOS_ENOENT;
		break;
	default:
		break;
	}

	switch (kind)
	{
	case TOS_KI_TASK:    return ki_task(index, (tos_ki_task *)rec);
	case TOS_KI_MEM:     return ki_mem((tos_ki_mem *)rec);
	case TOS_KI_BLOCK:   return ki_block(index, (tos_ki_block *)rec);
	case TOS_KI_PCI:     return ki_pci(index, (tos_ki_pci *)rec);
	case TOS_KI_USB_HC:  return ki_usb_hc(index, (tos_ki_usb_hc *)rec);
	case TOS_KI_USB_DEV: return ki_usb_dev(index, (tos_ki_usb_dev *)rec);
	case TOS_KI_NETIF:   return ki_netif(index, (tos_ki_netif *)rec);
	case TOS_KI_NETSTAT: return ki_netstat((tos_ki_netstat *)rec);
	case TOS_KI_ARP:     return ki_arp(index, (tos_ki_arp *)rec);
	case TOS_KI_TCP:     return ki_tcp(index, (tos_ki_tcp *)rec);
	case TOS_KI_DNS:     return ki_dns(index, (tos_ki_dns *)rec);
	case TOS_KI_DHCP:    return ki_dhcp((tos_ki_dhcp *)rec);
	case TOS_KI_MOUSE:   return ki_mouse((tos_ki_mouse *)rec);
	case TOS_KI_FB:      return ki_fb((tos_ki_fb *)rec);
	case TOS_KI_SYSTEM:  return ki_system((tos_ki_system *)rec);
	default:             return -TOS_EINVAL;
	}
}

/* kinfo(kind, index, buf, len) -> bytes copied */
int sys_kinfo(struct regs *r)
{
	uint32_t rec[TOS_KINFO_MAX / 4];
	uint32_t kind  = (uint32_t)r->ebx;
	uint32_t index = (uint32_t)r->ecx;
	uint32_t buf   = (uint32_t)r->edx;
	uint32_t len   = (uint32_t)r->esi;
	int rc;

	memset(rec, 0, sizeof(rec));
	rc = ki_fill(kind, index, rec);
	if (rc < 0) return rc;

	if (len > (uint32_t)rc) len = (uint32_t)rc;
	if (!user_range_ok(buf, len, 1)) return -TOS_EFAULT;
	copy_to_user(buf, rec, len);
	return (int)len;
}

/* ---------------------------------------------------------------------- */
/* kctl()                                                                  */
/* ---------------------------------------------------------------------- */

/* The network half: what "ifconfig" and "dhcp" ask for. */
static int kc_net(uint32_t op, const void *arg, uint32_t len)
{
	const tos_kc_net *net;

	switch (op)
	{
	case TOS_KC_DHCP:
		return netcfg_dhcp_now();

	case TOS_KC_DNS_FLUSH:
		dns_cache_flush();
		return 0;

	case TOS_KC_NET_SET:
		if (len < sizeof(tos_kc_net)) return -TOS_EINVAL;
		net = (const tos_kc_net *)arg;
		return netcfg_set(net->config, net->ip, net->mask, net->gateway,
		                  net->dns);

	default:
		return -TOS_EINVAL;
	}
}

/* kctl(op, arg, len) */
int sys_kctl(struct regs *r)
{
	uint32_t arg[TOS_KINFO_MAX / 4];
	uint32_t op   = (uint32_t)r->ebx;
	uint32_t uarg = (uint32_t)r->ecx;
	uint32_t len  = (uint32_t)r->edx;

	if (len > sizeof(arg)) return -TOS_EINVAL;
	if (len > 0 && copy_from_user(arg, uarg, len) != 0) return -TOS_EFAULT;

	if (op >= TOS_KC_HOSTNAME) return config_kctl(op, arg, len);

	/* Does not return: kernel.c says goodbye, kills every task and pulses
	*  the reset line. */
	if (op == TOS_KC_REBOOT)
	{
		reboot();
		return 0;
	}

	return kc_net(op, arg, len);
}

/* ---------------------------------------------------------------------- */
/* icmp_echo()                                                             */
/* ---------------------------------------------------------------------- */

/* Interrupts off and back to what they were, as every file that waits has
*  them (system.h has the idiom). */
static unsigned long ki_irq_save(void)
{
	unsigned long flags;

	__asm__ __volatile__ ("pushfl; popl %0; cli" : "=r" (flags) : : "memory");
	return flags;
}

static void ki_irq_restore(unsigned long flags)
{
	__asm__ __volatile__ ("pushl %0; popfl" : : "r" (flags) : "memory", "cc");
}

/* Blocks until the stack has processed a frame or ms are up. The count read
*  after the caller's drain closes the window in which a reply is processed
*  between the caller's look and this block: if it moved, look again. */
static void icmp_wait_turn(uint32_t seen, int ms)
{
	unsigned long flags;

	flags = ki_irq_save();
	if (net_rx_packets() == seen)
		task_wait(net_wait_channel(), ms);
	ki_irq_restore(flags);
}

/* icmp_echo(tos_icmp_echo *) -- one request, one reply or none.
*
*  The shell's ping, without the printing. Two things it has to get right,
*  and neither shows in icmp_send_echo()'s return value: the first request
*  to an address the ARP cache does not know cannot go out at all (see
*  ICMP_ARP_TRIES), and the reply is not returned by anything -- it is parsed
*  while this task waits and left in icmp_last_reply(), which is matched on
*  identifier AND sequence so that neither somebody else's ping nor a late
*  reply of our own is taken for this one.
*
*  KILLABLE, which is why it holds nothing across a wait: Ctrl+C on "ping"
*  makes the shell kill the program while it is blocked in here, and a task
*  that is killed while blocked simply never comes back. There is no
*  task_nokill_begin() anywhere on this path for that reason. */
int sys_icmp_echo(struct regs *r)
{
	tos_icmp_echo e;
	uint32_t uarg;
	uint32_t from;
	uint32_t seen;
	uint16_t id;
	uint16_t seq;
	int start;
	int elapsed;
	int left;
	int tries;
	int rc;

	uarg = (uint32_t)r->ebx;
	if (copy_from_user(&e, uarg, sizeof(e)) != 0) return -TOS_EFAULT;
	if (e.timeout_ms == 0 || e.timeout_ms > ICMP_TIMEOUT_MAX) return -TOS_EINVAL;
	if (!net_up() || net_ip() == 0) return -TOS_ENXIO;

	rc = icmp_send_echo(e.addr, e.id, e.seq);
	for (tries = 0; rc != 0 && tries < ICMP_ARP_TRIES; tries++)
	{
		net_queue_drain();
		sleep(ICMP_ARP_WAIT);
		rc = icmp_send_echo(e.addr, e.id, e.seq);
	}
	if (rc != 0) return -TOS_EHOSTUNREACH;

	start = timer_get_ticks();
	for (;;)
	{
		/* The reply is in the receive queue: drain first, then look, or
		*  every answer costs a whole extra turn. */
		net_queue_drain();
		seen = net_rx_packets();

		if (icmp_last_reply(&from, &id, &seq) && id == e.id && seq == e.seq)
		{
			elapsed = timer_get_ticks() - start;
			e.rtt_us = (elapsed > 0) ? (uint32_t)elapsed * 1000 : 0;
			e.from = from;
			e.ttl = 0;
			if (!user_range_ok(uarg, sizeof(e), 1)) return -TOS_EFAULT;
			copy_to_user(uarg, &e, sizeof(e));
			return 0;
		}

		elapsed = timer_get_ticks() - start;
		if (elapsed < 0 || elapsed >= (int)e.timeout_ms) break;

		left = (int)e.timeout_ms - elapsed;
		if (left > ICMP_POLL) left = ICMP_POLL;
		icmp_wait_turn(seen, left);
	}

	return -TOS_ETIMEDOUT;
}

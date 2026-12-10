/* TomatOS - mouse: where the pointer is and what it is
*  Desc: kinfo(TOS_KI_MOUSE), once.
*
*  The kernel shell's "mouse" was a live view: it took the mouse's event
*  queue and redrew one line as the pointer moved, with a self-test and a
*  way to set the field the pointer moves in. All of it reached into the
*  driver, and while the desktop runs the queue is the desktop's. What a
*  program can ask without taking anything away is this record: which
*  kind of mouse has reported, where the pointer is, what is held down and
*  how many packets have arrived. A count that does not move while the
*  mouse does is the answer to most mouse questions.
*/
#include <stdio.h>
#include <tomatos/sys.h>

int main(int argc, char **argv)
{
	tos_ki_mouse m;
	int rc;

	(void)argv;
	if (argc > 1)
	{
		iprintf("Syntax: mouse\n");
		iprintf("          show where the pointer is and which mouse moves it\n");
		return 2;
	}

	rc = tos_kinfo(TOS_KI_MOUSE, 0, &m, sizeof(m));
	if (rc < 0)
	{
		iprintf("mouse: the kernel does not say (%d).\n", rc);
		return 1;
	}

	iprintf("Mouse:    ");
	if (m.sources == 0) iprintf("none has reported");
	if (m.sources & TOS_KI_MOUSE_PS2) iprintf("PS/2");
	if ((m.sources & TOS_KI_MOUSE_PS2) && (m.sources & TOS_KI_MOUSE_USB))
		iprintf(" and ");
	if (m.sources & TOS_KI_MOUSE_USB) iprintf("USB");
	iprintf("\n");
	iprintf("Pointer:  %ld, %ld\n", (long)m.x, (long)m.y);
	iprintf("Buttons:  %s%s%s%s\n", m.buttons == 0 ? "none" : "",
	        (m.buttons & 1) ? "left " : "", (m.buttons & 4) ? "middle " : "",
	        (m.buttons & 2) ? "right" : "");
	iprintf("Packets:  %lu since boot\n", (unsigned long)m.events);
	return 0;
}

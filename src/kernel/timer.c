/*
 * timer.c - 8253/8254 programmable interval timer on IRQ0.
 *
 * The only thing the timer is needed for at this milestone is the time
 * field in MSG, which Win16 code reads and which double-click detection
 * will need shortly. 100 Hz is plenty for that and cheap enough that the
 * tick never competes with painting.
 */

#include "smp.h"
#include "mmsys.h"
#include "midi.h"
#include "seq.h"
#include "timer.h"
#include "signal.h"
#include "idt.h"
#include "io.h"
#include "thread.h"
#include "voice.h"
#include "snd.h"
#include "usb.h"
#include "ps2.h"
#include "screenlog.h"
#include "serial.h"
#include "net.h"

#define PIT_CH0     0x40
#define PIT_CMD     0x43
#define PIT_HZ      1193182u        /* the old 14.31818 MHz colourburst / 12 */
#define TICK_HZ     1000u
/*
 * **A MILLISECOND TICK, AND THE OLD WORK ON EVERY TENTH (18.9).** The
 * clock ran at 100 Hz and a DOS program's own timer interrupts can only
 * be handed to it when the kernel has control - so DOOM's 140 Hz arrived
 * in pairs and gaps of up to 20 ms, and its sound library, which mixes
 * ONE block after the card's on each of those ticks, skipped whatever
 * block the card got through in a gap: the crackle after every gunshot on
 * the first notebook. Read off DOOM.EXE: the mixer at 124870h, registered
 * with its timer service at the full rate. A real PC delivered every tick
 * on time; at 1 kHz this one is never more than a millisecond late.
 *
 * Everything that ran per tick still runs at 100 Hz - the scheduler's
 * slice, USB polling, the sound queues, the watchdog - so that the only
 * thing that changes is how often the kernel gets control, and timer_ms
 * counts real milliseconds.
 */
#define WORK_EVERY  10u

static volatile uint32_t g_ticks;

static void timer_irq(struct regs *r)
{
    g_ticks++;
    cpuload_tick(0, &r->rip);       /* the Task List's measure, 41 */
    if (g_ticks % WORK_EVERY) return;

    /* The scheduler's heartbeat. It only marks that a switch is wanted;
       the decision to act is taken after the EOI, in isr_dispatch. */
    /* The SOUND module's voice queue: notes are turned into samples
       here because a Win16 task is never preempted, so a thread doing it
       would only run when the program asked for a message. */
    voice_tick();

    /* And the waveform device's queue, for the same reason: audio is
       the one thing here that cannot wait for an application to ask
       for a message. Only the SAMPLES move here - a finished buffer is
       recorded and announced from the message loop, because saying so
       means writing into the program's own memory and posting to a
       queue it may be walking. See wave_deliver. */
    wave_tick();

    /* And the MIDI synthesiser, which goes on sounding a held note
       while nobody sends it anything - see midi.c. */
    seq_tick();
    midi_tick();

    /* And a USB keyboard and mouse, which report into a ring the
       controller fills; draining it here rather than when a program
       asks for a message is what lets a key repeat while a program is
       busy, the way a PS/2 keyboard's own firmware repeated it. */
    usb_tick();

    /* And PS/2, but only on a machine whose controller never
       interrupts - which the first real one did not. */
    ps2_poll();

    /* And HD Audio, on the same terms - see hda_tick. */
    hda_tick();

    /* And a Realtek card, whose line may lose an edge the same way. */
    realtek_tick();

    /* The stall watchdog, which only the debug boot entry arms. */
    screenlog_tick(r);

    sig_tick((DWORD)g_ticks * (1000u / TICK_HZ));
    sched_tick((DWORD)g_ticks * (1000u / TICK_HZ));
}

uint32_t timer_ticks(void)
{
    return g_ticks;
}

DWORD timer_ms(void)
{
    return (DWORD)g_ticks * (1000u / TICK_HZ);
}

void timer_init(void)
{
    uint32_t divisor = PIT_HZ / TICK_HZ;

    /* Channel 0, low byte then high byte, mode 3 (square wave), binary. */
    outb(PIT_CMD, 0x36);
    outb(PIT_CH0, (uint8_t)(divisor & 0xFF));
    outb(PIT_CH0, (uint8_t)((divisor >> 8) & 0xFF));

    irq_install(0, timer_irq);
    irq_unmask(0);

    kprintf("tmr: pit at %u Hz, divisor %u\n", TICK_HZ, divisor);
}

# Contributing to Mullion

Bug reports, compatibility reports and pull requests are all welcome. This
page says how, and the few rules that keep the project what it is.

## Reporting a problem

Use the issue templates: **a bug** for something Mullion itself does wrong,
**a program that does not work** for a Windows 3.x or DOS program that fails.
Security problems go through private reporting instead - see
[SECURITY.md](SECURITY.md).

The most useful thing a report can carry is the **boot log**. Every boot
writes one to the stick's or disk's `MULLIONLOG` partition, which appears as
a drive on another computer, named `BOOTnnnn date time.LOG`. If Mullion
offered to make an **error report** after a fault, attach the `REPORTnnnn`
file it saved instead: it is the log with private details scrubbed out.

A raw boot log can contain the names of nearby Wi-Fi networks, local network
addresses and file names. Read it before attaching it, and remove anything
you would rather not publish.

## The rules that matter most

- **Clean room.** Public documentation only: the Windows 3.1 SDK headers,
  Petzold, Pietrek's *Windows Internals*, Schulman's *Undocumented Windows*,
  and observing a program you lawfully own as it runs. Do not copy from Wine,
  TWIN or HX-DOS, and do not contribute anything derived from Microsoft's
  source code. Permissively licensed open source (MIT, BSD, ISC) may be
  ported, with its notice kept and recorded.
- **No Microsoft assets.** Not a program, a DLL, an icon, a cursor, a bitmap
  or a font. Artwork is drawn here, as readable art in the generators under
  `tools/`, so anyone can see where every pixel came from. Programs you
  measure against stay on your own machine - the build picks them up from
  `build/` if they are there and never commits them.
- **Sentences in our own words.** A menu item, a button caption or a field
  label stays word for word, because that is how a program is operated; an
  error message, a status line or help text is written here.
  `tools/copycheck.py` checks it against the media you hold.
- **Fidelity is measured, not remembered.** The look is Windows 3.1 to the
  pixel. A value that is not known for certain is a question to settle -
  with a capture, the display driver's own bitmaps, or the program's
  resources - and is recorded as unverified until it is. See "Visual
  fidelity" in [CLAUDE.md](CLAUDE.md).

## Making a change

1. **Work against the `dev` branch.** Pull requests go to `dev`; `main` is
   what test builds and releases are made from.
2. **Build it.** The build runs under Linux or WSL: `make` builds the
   kernel and `make iso` a bootable image. The requirements are in the
   README's "Building from source".
3. **Run the checks.** A self-test boot - the boot menu's SELF-TEST entry,
   or any of the Makefile's test targets, of which `make test-input` is the
   quick one - runs every subsystem's check. Every check prints
   `selftest OK` or `WRONG` with a score. A change to a subsystem should
   keep its check at full score, and new code should come with a check that
   fails when the code is wrong - put the fault in on purpose once and see
   it fail.
4. **Keep the build warning-free** with the project's flags, including the
   stack-frame limit.
5. **Commit messages** are in the imperative with a scope prefix, for
   example `gdi: add PatBlt with solid and patterned brushes`, with a body
   that says what was found and how it was checked.

## Where to start reading

- [README.md](README.md) - what Mullion is and how to try it.
- [CLAUDE.md](CLAUDE.md) - the settled decisions, the fidelity ledger, the
  milestone list and the gotchas paid for along the way.
- [docs/milestones.md](docs/milestones.md) - every milestone written up at
  length.

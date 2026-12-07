# Spike: can a 64-bit kernel run our 16-bit code?
#
# Standalone on purpose. It shares no source with the kernel, so that
# whatever it proves it proves about the processor rather than about our
# own scaffolding.
#
#   make        build spike.elf
#   make iso    bootable ISO
#   make run    QEMU, serial on stdio
#   make test   boot headless and print the verdict

CC      := gcc
LD      := ld

OVMF_CODE := /usr/share/OVMF/OVMF_CODE_4M.fd
OVMF_VARS := /usr/share/OVMF/OVMF_VARS_4M.fd

CFLAGS  := $(CFLAGS_EXTRA) -m64 -std=c99 -ffreestanding -fno-pie -fno-stack-protector \
           -fno-asynchronous-unwind-tables -fno-builtin -mno-red-zone \
           -mcmodel=small -mno-sse -mno-mmx -Wall -Wextra -O2
ASFLAGS := -m64 -c

OBJS    := build/boot.o build/low.o build/main.o build/font8_data.o

all: spike.elf

build:
	mkdir -p build

build/%.o: %.S | build
	$(CC) $(ASFLAGS) $< -o $@

build/%.o: %.c | build
	$(CC) $(CFLAGS) -c $< -o $@

font8_data.c: mkfont8.py
	python3 mkfont8.py $@

build/main.o: font8_data.c

spike.elf: $(OBJS) linker.ld
	$(LD) -m elf_x86_64 -T linker.ld -nostdlib -z noexecstack -o $@ $(OBJS)
	@echo "spike.elf: $$(stat -c%s $@) bytes"

iso: spike.elf grub.cfg
	mkdir -p isodir/boot/grub
	cp spike.elf isodir/boot/
	cp grub.cfg isodir/boot/grub/
	grub-mkrescue -o spike.iso isodir 2>/dev/null

# A single self-contained EFI binary: grub-mkstandalone packs the config,
# every module GRUB needs and the kernel itself into one executable with
# an internal memdisk. Nothing is looked up on a filesystem afterwards.
#
# That matters because a grub-mkrescue ISO written to a USB stick boots
# its embedded FAT image and then has to go and find its modules back on
# the ISO9660 filesystem. When that fails - and on some firmware it does -
# GRUB drops to a rescue prompt it has no video to draw, which looks
# exactly like a hang.
#
# Copy the result to a FAT32 stick as EFI/BOOT/BOOTX64.EFI. No imaging
# tool, no DD mode, no partition type to get right.
GRUB_MODULES := multiboot2 all_video video video_fb gfxterm font part_gpt \
                part_msdos fat iso9660 normal echo test configfile \
                efi_gop efi_uga

BOOTX64.EFI: spike.elf grub-standalone.cfg
	grub-mkstandalone -O x86_64-efi -o $@ \
		--modules="$(GRUB_MODULES)" \
		"boot/grub/grub.cfg=grub-standalone.cfg" \
		"boot/spike.elf=spike.elf"
	@echo "BOOTX64.EFI: $$(stat -c%s $@) bytes"

efi: BOOTX64.EFI

# An ESP image, for anyone who would rather write an image than copy a
# file. 64MB FAT32 with the one file in it.
spike-usb.img: BOOTX64.EFI
	rm -f $@
	dd if=/dev/zero of=$@ bs=1M count=64 status=none
	mkfs.vfat -F 32 -n WIN311SPIKE $@ >/dev/null
	mmd -i $@ ::/EFI ::/EFI/BOOT
	mcopy -i $@ BOOTX64.EFI ::/EFI/BOOT/BOOTX64.EFI
	@echo "spike-usb.img: 64MB FAT32 ESP"

usb: spike-usb.img

# Boot the standalone EFI the way a real machine would: an ESP, no ISO.
test-efi: spike-usb.img
	@cp $(OVMF_VARS) build/vars.fd
	@timeout 40 qemu-system-x86_64 \
		-drive if=pflash,format=raw,readonly=on,file=$(OVMF_CODE) \
		-drive if=pflash,format=raw,file=build/vars.fd \
		-drive format=raw,file=spike-usb.img \
		-serial file:build/spike-efi.log \
		-display none -m 256M -no-reboot >/dev/null 2>&1 || true
	@cat build/spike-efi.log

# The test that actually answers the errata question. Everything else
# here runs under TCG, which EMULATES the processor - passing there says
# nothing about what real silicon does with 16-bit compatibility mode.
# Under KVM the guest's instructions are decoded and executed by the
# physical CPU, so this exercises the thing we are unsure about.
#
# Needs /dev/kvm. Inside WSL that means nestedVirtualization=true in
# .wslconfig and "sudo modprobe kvm_amd" (or kvm_intel) after a restart.
# -accel kvm without a tcg fallback is deliberate: it must fail loudly
# rather than quietly emulate and look like a pass.
test-kvm: iso
	@sudo modprobe kvm_amd 2>/dev/null || sudo modprobe kvm_intel 2>/dev/null || true
	@{ sleep 12; echo "info kvm"; sleep 1; echo "quit"; } | \
		sudo qemu-system-x86_64 -accel kvm -cpu host -cdrom spike.iso \
		-serial file:build/spike-kvm.log -monitor stdio -display none \
		-m 512M -no-reboot 2>&1 | grep -i "kvm support" || true
	@cat build/spike-kvm.log

run: iso
	qemu-system-x86_64 -cdrom spike.iso -serial stdio -display none -m 256M

# The whole point: boot, print the verdict, quit. No display, no input.
test: iso
	@timeout 25 qemu-system-x86_64 -cdrom spike.iso \
		-serial file:build/spike.log -display none -m 256M \
		-no-reboot -no-shutdown >/dev/null 2>&1 || true
	@cat build/spike.log

# The same test through UEFI firmware rather than a legacy BIOS. This is
# the one that matters for modern hardware: a machine built this decade
# boots UEFI and may have no CSM at all, so a BIOS-only ISO does not fail
# to run - it fails to appear.
test-uefi: iso
	@cp $(OVMF_VARS) build/vars.fd
	@timeout 40 qemu-system-x86_64 \
		-drive if=pflash,format=raw,readonly=on,file=$(OVMF_CODE) \
		-drive if=pflash,format=raw,file=build/vars.fd \
		-cdrom spike.iso -serial file:build/spike-uefi.log \
		-display none -m 256M -no-reboot >/dev/null 2>&1 || true
	@cat build/spike-uefi.log

clean:
	rm -rf build isodir spike.elf spike.iso BOOTX64.EFI spike-usb.img

.PHONY: all iso efi usb run test test-uefi test-efi test-kvm clean

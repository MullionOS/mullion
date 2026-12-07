#ifndef VIRTIO_GPU_H
#define VIRTIO_GPU_H

/* A virtio-gpu display, set to the boot menu's size or the display's
   own, which replaces the firmware's framebuffer. 14.5. */
void virtio_gpu_init(void);

#endif

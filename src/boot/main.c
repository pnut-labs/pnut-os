/****************************************************************************
 * pnut-os/src/boot/main.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* The boot program: the boot screen, the first thing pnut-os shows after
 * a reset.  NxInit runs it before anything else and waits for it
 * (etc/init.d/pnut.rc), so it only writes a picture into the screen's
 * frame, asks for a full refresh, which clears what the glass showed
 * before the reset, and exits; the UC8253's driver refreshes the panel
 * from a thread of its own (LCD_UC8253_ASYNC), so that the boot goes on
 * meanwhile.  It runs before the system program, so before Board: the
 * screen is the first framebuffer, as on every target with one.
 *
 *   pnut_boot [<picture> [<framebuffer>]]
 *
 * Whatever fails, it logs why and exits with success: a boot with no boot
 * screen is still a boot.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <nuttx/config.h>

#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <syslog.h>
#include <unistd.h>

#include <nuttx/video/fb.h>
#ifdef CONFIG_LCD_UC8253
#  include <nuttx/lcd/uc8253.h>
#endif

#include "boot.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

/* The picture, made as /etc is staged from the one its test draws
 * (tools/stage-etc.sh), and the screen
 */

#define BOOT_PICTURE  "/etc/pnut/boot.pbm"
#define BOOT_SCREEN   "/dev/fb0"

/****************************************************************************
 * Private Functions
 ****************************************************************************/

/* Put the picture on the screen: 0, or a negated errno value */

static int boot_show(FAR const char *path, FAR const char *screen)
{
  struct boot_picture_s pic;
  struct fb_videoinfo_s vinfo;
  struct fb_planeinfo_s pinfo;
  struct fb_area_s area;
  FAR uint8_t *data = NULL;
  FAR void *mem;
  ssize_t len;
  int ret;
  int fd;

  fd = open(screen, O_RDWR | O_CLOEXEC);
  if (fd < 0)
    {
      syslog(LOG_WARNING, "boot: no screen %s: %d\n", screen, -errno);
      return -ENODEV;
    }

  /* A 1-bit frame, packed as the system UI's is (src/ui/fb.c) */

  memset(&pinfo, 0, sizeof(pinfo));
  if (ioctl(fd, FBIOGET_VIDEOINFO, (unsigned long)&vinfo) < 0 ||
      ioctl(fd, FBIOGET_PLANEINFO, (unsigned long)&pinfo) < 0)
    {
      ret = -errno;
      syslog(LOG_WARNING, "boot: cannot read the screen's format: %d\n",
             ret);
      goto errout;
    }

  if (vinfo.fmt != FB_FMT_Y1 || pinfo.bpp != 1)
    {
      ret = -ENOTSUP;
      syslog(LOG_WARNING, "boot: the screen is not 1 bit\n");
      goto errout;
    }

  len = boot_load(path, BOOT_HEADER_MAX + pinfo.fblen, &data);
  if (len < 0)
    {
      ret = len;
      syslog(LOG_WARNING, "boot: no picture %s: %d\n", path, ret);
      goto errout;
    }

  ret = boot_parse(data, len, &pic);
  if (ret < 0 || pic.width != vinfo.xres || pic.height != vinfo.yres)
    {
      ret = -EINVAL;
      syslog(LOG_WARNING, "boot: %s is not a picture of %ux%u\n", path,
             (unsigned int)vinfo.xres, (unsigned int)vinfo.yres);
      goto errout;
    }

  mem = mmap(NULL, pinfo.fblen, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
  if (mem == MAP_FAILED)
    {
      ret = -errno;
      syslog(LOG_WARNING, "boot: cannot map the screen: %d\n", ret);
      goto errout;
    }

  ret = boot_draw(&pic, mem, pinfo.stride, vinfo.xres, vinfo.yres);
  munmap(mem, pinfo.fblen);
  if (ret < 0)
    {
      syslog(LOG_WARNING, "boot: the frame is too narrow: %d\n", ret);
      goto errout;
    }

  /* A full refresh: the glass shows what it showed before the reset,
   * which a partial one would leave a ghost of.  It is the first refresh
   * after the reset, which the UC8253's driver would otherwise begin with
   * a clear to white; being full, it goes out alone, a second sooner.
   */

#ifdef CONFIG_LCD_UC8253
  if (ioctl(fd, UC8253_IOC_FULLREFRESH, 0) < 0)
    {
      syslog(LOG_WARNING, "boot: no full refresh: %d\n", -errno);
    }
#endif

  area.x = 0;
  area.y = 0;
  area.w = vinfo.xres;
  area.h = vinfo.yres;
  ret = ioctl(fd, FBIO_UPDATE, (unsigned long)&area) < 0 ? -errno : 0;
  if (ret < 0)
    {
      syslog(LOG_WARNING, "boot: the screen refused the picture: %d\n",
             ret);
    }

errout:
  free(data);
  close(fd);
  return ret;
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int main(int argc, FAR char *argv[])
{
  boot_show(argc > 1 ? argv[1] : BOOT_PICTURE,
            argc > 2 ? argv[2] : BOOT_SCREEN);
  return EXIT_SUCCESS;
}

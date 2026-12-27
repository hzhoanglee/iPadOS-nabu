#!/usr/bin/env python3
"""pen-fw-from-boot.py BOOT.img OUT.bin: the touch controller's pen firmware out of an Android boot image.

Android kernels for nabu with the "pen_update" option carry novatek_nt36523_k82_fw01_pen.bin (version 0x35) next
to the older novatek_nt36523_k82_fw01.bin. With it the controller also places the second generation Smart Pen
right up to the edges of the screen. Build the kernel with TOUCH_FW=OUT.bin. The file stays yours: do not commit it."""
import struct
import sys
import zlib

SIZE, VERSION, HEADER = 0x30000, 0x35, struct.pack('<I', 0x200)


def kernel_of(image):
    if image[:8] != b'ANDROID!':
        return image
    size, = struct.unpack_from('<I', image, 8)
    header_version, = struct.unpack_from('<I', image, 40)
    page = 4096 if header_version >= 3 else struct.unpack_from('<I', image, 36)[0]
    kernel = image[page:page + size]
    return zlib.decompressobj(31).decompress(kernel) if kernel[:2] == b'\x1f\x8b' else kernel


def pen_firmware(kernel):
    end = kernel.find(b'NVT')
    while end >= 0:
        start = end + 3 - SIZE
        firmware = kernel[max(start, 0):end + 3]
        if len(firmware) == SIZE and firmware[:4] == HEADER and firmware[-0x1000] == VERSION and \
                firmware[-0xfff] == 255 - VERSION:
            return firmware
        end = kernel.find(b'NVT', end + 1)
    return None


def main():
    if len(sys.argv) != 3:
        sys.exit(__doc__)
    with open(sys.argv[1], 'rb') as f:
        firmware = pen_firmware(kernel_of(f.read()))
    if firmware is None:
        sys.exit('pen-fw-from-boot.py: no pen firmware (version %#x) in %s' % (VERSION, sys.argv[1]))
    with open(sys.argv[2], 'wb') as f:
        f.write(firmware)
    print('pen-fw-from-boot.py: version %#x, %d bytes: %s' % (VERSION, SIZE, sys.argv[2]))


if __name__ == '__main__':
    main()

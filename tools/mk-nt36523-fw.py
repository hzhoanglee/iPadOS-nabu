#!/usr/bin/env python3
import sys

# mk-nt36523-fw.py FIRMWARE HEADER [pen]: the pen firmware gets names of its own

data = open(sys.argv[1], 'rb').read()
rows = [', '.join('0x%02x' % b for b in data[i:i + 16]) + ',' for i in range(0, len(data), 16)]
name = 'nt36523_pen_fw' if sys.argv[3:] == ['pen'] else 'nt36523_fw'
with open(sys.argv[2], 'w') as out:
    out.write('/* Generated from %s by tools/mk-nt36523-fw.py. Do not edit. */\n' % sys.argv[1].rsplit('/', 1)[-1])
    out.write('#ifndef _HAKIOS_%s_H\n#define _HAKIOS_%s_H\n\n' % (name.upper(), name.upper()))
    out.write('#define %s_LENGTH %d\n\n' % (name.upper(), len(data)))
    out.write('static const unsigned char %s[%s_LENGTH] = {\n' % (name, name.upper()))
    out.write(''.join('\t' + r + '\n' for r in rows))
    out.write('};\n\n#endif\n')

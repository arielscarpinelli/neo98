/* SPDX-License-Identifier: GPL-2.0-or-later */
/* What the pyramids of Neo98 (tools/d3d_pyramid_fixture.c and
   tools/d3d89_pyramid_fixture.c) say, for the log of NeoXP: they are compiled
   with this function in the place of OutputDebugStringA. */
#include "nt_gui.h"
void STD PyramidSay(const char *text)
{
    WCHAR line[300];
    int n = 0;
    while (*text && n < 297)
        line[n++] = (unsigned char)*text++;
    line[n++] = '\n';
    line[n] = 0;
    Say(line);
}

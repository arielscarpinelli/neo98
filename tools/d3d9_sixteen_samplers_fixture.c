/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Direct3D 9 pixel shaders of model 2.0 that sample one texture of sixteen,
   and one that adds nine of them. Every sampler has its own colour, and the
   ones after the eighth their own address mode too. */
#define COBJMACROS
#include <windows.h>
#include <d3d9.h>
void *memset(void *p, int c, unsigned n) { for (char *q = p; n--;) *q++ = (char)c; return p; }
void *memcpy(void *p, const void *s, unsigned n) { char *q = p; const char *r = s; while (n--) *q++ = *r++; return p; }
static HANDLE report;
static void line(const char *format, ...)
{
    char text[200]; DWORD n; va_list list;
    va_start(list, format); wvsprintfA(text, format, list); va_end(list);
    lstrcatA(text, "\r\n"); WriteFile(report, text, lstrlenA(text), &n, 0);
}
static void check(HRESULT hr, int step) { if (FAILED(hr)) { line("step %d failed %08x", step, hr); ExitProcess(step); } }
static IDirect3DDevice9 *dev;
static IDirect3DSurface9 *target, *copy;
static const struct { float x, y, z, w, u, v; } square[4] = {
    {0, 0, .5f, 1, 0, 0}, {64, 0, .5f, 1, 2, 0}, {0, 64, .5f, 1, 0, 2}, {64, 64, .5f, 1, 2, 2}};
/* Draws with the samplers `first` to `last` added up, and reports the picture
   at a quarter and at three quarters: inside the texture and past its edge. */
static void draw(const char *name, unsigned first, unsigned last)
{
    DWORD t[128]; unsigned n = 0; D3DLOCKED_RECT locked; IDirect3DPixelShader9 *program;
    t[n++] = 0xffff0200;
    t[n++] = 0x0200001f; t[n++] = 0x80000000; t[n++] = 0xb00f0000;                       /* dcl t0 */
    for (unsigned s = first; s <= last; ++s) { t[n++] = 0x0200001f; t[n++] = 0x90000000; t[n++] = 0xa00f0800 | s; }   /* dcl_2d s# */
    /* All the reads come first: one into a register used before would be a
       dependent read, and a shader has four of those. */
    for (unsigned s = first; s <= last; ++s) { t[n++] = 0x03000042; t[n++] = 0x800f0000 | (s - first); t[n++] = 0xb0e40000; t[n++] = 0xa0e40800 | s; }   /* texld r#, t0, s# */
    for (unsigned r = 1; r <= last - first; ++r) { t[n++] = 0x03000002; t[n++] = 0x800f0000; t[n++] = 0x80e40000; t[n++] = 0x80e40000 | r; }   /* add r0, r0, r# */
    t[n++] = 0x02000001; t[n++] = 0x800f0800; t[n++] = 0x80e40000; t[n++] = 0xffff;       /* mov oC0, r0 */
    check(IDirect3DDevice9_CreatePixelShader(dev, t, &program), 20);
    check(IDirect3DDevice9_SetPixelShader(dev, program), 21);
    check(IDirect3DDevice9_Clear(dev, 0, 0, D3DCLEAR_TARGET, 0xff0000ff, 0, 0), 22);
    check(IDirect3DDevice9_BeginScene(dev), 23);
    check(IDirect3DDevice9_DrawPrimitiveUP(dev, D3DPT_TRIANGLESTRIP, 2, square, sizeof square[0]), 24);
    check(IDirect3DDevice9_EndScene(dev), 25);
    check(IDirect3DDevice9_GetRenderTargetData(dev, target, copy), 26);
    check(IDirect3DSurface9_LockRect(copy, &locked, 0, D3DLOCK_READONLY), 27);
    line("%s %u %06x %06x", name, first, *(DWORD *)((char *)locked.pBits + 8 * locked.Pitch + 8 * 4) & 0xffffff,
         *(DWORD *)((char *)locked.pBits + 40 * locked.Pitch + 40 * 4) & 0xffffff);
    IDirect3DSurface9_UnlockRect(copy);
    IDirect3DDevice9_SetPixelShader(dev, 0);
    IDirect3DPixelShader9_Release(program);
}
void mainCRTStartup(void)
{
    D3DPRESENT_PARAMETERS present = {0}; IDirect3D9 *d3d; D3DLOCKED_RECT locked;
    IDirect3DStateBlock9 *block; IDirect3DTexture9 *texture[16];
    IDirect3D9 *(WINAPI *create)(UINT);
    const HWND window = CreateWindowExA(0, "STATIC", "samplers", WS_POPUP | WS_VISIBLE, 0, 0, 64, 64, 0, 0, 0, 0);
    report = CreateFileA("C:\\SAMPLERS.TXT", GENERIC_WRITE, 0, 0, CREATE_ALWAYS, 0, 0);
    create = (void *)GetProcAddress(LoadLibraryA("D3D9.DLL"), "Direct3DCreate9");
    if (!create || !(d3d = create(D3D_SDK_VERSION))) { line("DirectX 9 missing"); ExitProcess(3); }
    present.Windowed = TRUE; present.SwapEffect = D3DSWAPEFFECT_DISCARD; present.BackBufferFormat = D3DFMT_UNKNOWN;
    present.BackBufferWidth = present.BackBufferHeight = 64; present.hDeviceWindow = window;
    check(IDirect3D9_CreateDevice(d3d, 0, D3DDEVTYPE_HAL, window, D3DCREATE_HARDWARE_VERTEXPROCESSING, &present, &dev), 1);
    check(IDirect3DDevice9_CreateRenderTarget(dev, 64, 64, D3DFMT_A8R8G8B8, 0, 0, FALSE, &target, 0), 2);
    check(IDirect3DDevice9_CreateOffscreenPlainSurface(dev, 64, 64, D3DFMT_A8R8G8B8, D3DPOOL_SYSTEMMEM, &copy, 0), 3);
    check(IDirect3DDevice9_SetRenderTarget(dev, 0, target), 4);
    check(IDirect3DDevice9_SetFVF(dev, D3DFVF_XYZRHW | D3DFVF_TEX1), 5);
    IDirect3DDevice9_SetRenderState(dev, D3DRS_ZENABLE, FALSE);
    IDirect3DDevice9_SetRenderState(dev, D3DRS_CULLMODE, D3DCULL_NONE);
    /* The left half of every texture is its colour, the right half black:
       past the edge a texture that repeats answers the colour again, a
       clamped one black. Sampler n is 10h + n, n, 0. */
    for (unsigned s = 0; s < 16; ++s)
    {
        check(IDirect3DDevice9_CreateTexture(dev, 16, 16, 1, 0, D3DFMT_X8R8G8B8, D3DPOOL_MANAGED, &texture[s], 0), 6);
        check(IDirect3DTexture9_LockRect(texture[s], 0, &locked, 0, 0), 7);
        for (unsigned y = 0; y < 16; ++y)
            for (unsigned x = 0; x < 16; ++x)
                ((DWORD *)((char *)locked.pBits + y * locked.Pitch))[x] = x < 8 ? (0x10 + s) << 16 | s << 8 : 0;
        IDirect3DTexture9_UnlockRect(texture[s], 0);
        check(IDirect3DDevice9_SetTexture(dev, s, (IDirect3DBaseTexture9 *)texture[s]), 8);
        IDirect3DDevice9_SetSamplerState(dev, s, D3DSAMP_ADDRESSU, s & 1 ? D3DTADDRESS_CLAMP : D3DTADDRESS_WRAP);
    }
    for (unsigned s = 0; s < 16; ++s) draw("one", s, s);
    draw("nine", 0, 8);
    draw("nine", 7, 15);
    /* A state block brings back the texture and the address mode of sampler 9. */
    check(IDirect3DDevice9_CreateStateBlock(dev, D3DSBT_ALL, &block), 9);
    IDirect3DDevice9_SetTexture(dev, 9, (IDirect3DBaseTexture9 *)texture[2]);
    IDirect3DDevice9_SetSamplerState(dev, 9, D3DSAMP_ADDRESSU, D3DTADDRESS_WRAP);
    draw("changed", 9, 9);
    check(IDirect3DStateBlock9_Apply(block), 10);
    draw("restored", 9, 9);
    line("end");
    CloseHandle(report); ExitProcess(0);
}

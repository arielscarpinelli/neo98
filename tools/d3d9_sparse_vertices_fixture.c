// SPDX-License-Identifier: GPL-2.0-or-later
/* Small indexed draws out of a large vertex buffer, as games send them that
   keep many objects in one buffer and name all of it as the range of each
   draw. tools/test_d3d9_sparse_vertices_host.py builds and runs this. */
#define WIN32_LEAN_AND_MEAN
#define CINTERFACE
#define COBJMACROS
#include <windows.h>
#include <d3d9.h>
void *memset(void *p, int c, unsigned n) { for (char *q = p; n--;) *q++ = (char)c; return p; }
void *memcpy(void *p, const void *s, unsigned n) { char *q = p; const char *r = s; while (n--) *q++ = *r++; return p; }
int _fltused;
enum { Vertices = 8192, Size = 64, Draws = 4000 };
typedef struct { float x, y, z; DWORD colour; float u, v; } Vertex;
static HANDLE report;
static IDirect3DDevice9 *dev;
static IDirect3DSurface9 *target, *copy;
static void line(const char *format, ...)
{
    char text[200]; DWORD n; va_list list;
    va_start(list, format); wvsprintfA(text, format, list); va_end(list);
    lstrcatA(text, "\r\n"); WriteFile(report, text, lstrlenA(text), &n, 0);
}
static void check(HRESULT hr, int step) { if (FAILED(hr)) { line("step %d failed %08x", step, hr); ExitProcess(step); } }
/* The colours of the left and the right half. */
static void picture(const char *name)
{
    D3DLOCKED_RECT locked;
    check(IDirect3DDevice9_GetRenderTargetData(dev, target, copy), 30);
    check(IDirect3DSurface9_LockRect(copy, &locked, 0, D3DLOCK_READONLY), 31);
    line("%s %06x %06x", name, *(DWORD *)((char *)locked.pBits + 32 * locked.Pitch + 16 * 4) & 0xffffff,
         *(DWORD *)((char *)locked.pBits + 32 * locked.Pitch + 48 * 4) & 0xffffff);
    IDirect3DSurface9_UnlockRect(copy);
}
static void begin(void)
{
    check(IDirect3DDevice9_Clear(dev, 0, 0, D3DCLEAR_TARGET, 0xff000000, 0, 0), 32);
    check(IDirect3DDevice9_BeginScene(dev), 33);
}
/* The places of the corners of the two halves: far apart and out of order. */
static const unsigned places[8] = {8191, 3, 5000, 1234, 0, 7000, 42, 4096};
static const DWORD colours[2] = {0xffff8000, 0xff0080ff};
/* All of the buffer covers the picture in green; only the eight places hold the halves. */
static void fill(IDirect3DVertexBuffer9 *buffer, unsigned base, DWORD left, DWORD right)
{
    Vertex *v;
    check(IDirect3DVertexBuffer9_Lock(buffer, 0, 0, (void **)&v, 0), 20);
    for (unsigned i = 0; i < Vertices + base; ++i)
    {
        v[i].x = i & 1 ? 3.f : -3.f; v[i].y = i & 2 ? 3.f : -3.f; v[i].z = .5f;
        v[i].colour = 0xff00ff00; v[i].u = v[i].v = .5f;
    }
    for (unsigned i = 0; i < 8; ++i)
    {
        Vertex *const p = v + base + places[i];
        p->x = (i & 1 ? 0.f : -1.f) + (i < 4 ? 0.f : 1.f); p->y = i & 2 ? -1.f : 1.f; p->z = .5f;
        p->colour = i < 4 ? left : right;
    }
    IDirect3DVertexBuffer9_Unlock(buffer);
}
static IDirect3DTexture9 *texture(DWORD colour)
{
    IDirect3DTexture9 *t; D3DLOCKED_RECT locked;
    check(IDirect3DDevice9_CreateTexture(dev, 4, 4, 1, 0, D3DFMT_X8R8G8B8, D3DPOOL_MANAGED, &t, 0), 21);
    check(IDirect3DTexture9_LockRect(t, 0, &locked, 0, 0), 22);
    for (unsigned y = 0; y < 4; ++y) for (unsigned x = 0; x < 4; ++x) ((DWORD *)((char *)locked.pBits + y * locked.Pitch))[x] = colour;
    IDirect3DTexture9_UnlockRect(t, 0);
    return t;
}
static void half(unsigned base, unsigned side) { check(IDirect3DDevice9_DrawIndexedPrimitive(dev, D3DPT_TRIANGLELIST, base, 0, Vertices, side * 6, 2), 34); }
void mainCRTStartup(void)
{
    static const D3DVERTEXELEMENT9 elements[] = {{0, 0, D3DDECLTYPE_FLOAT3, 0, D3DDECLUSAGE_POSITION, 0},
                                                 {0, 12, D3DDECLTYPE_D3DCOLOR, 0, D3DDECLUSAGE_COLOR, 0}, D3DDECL_END()};
    static const DWORD code[] = {0xfffe0101, 31, 0x80000000, 0x900f0000, 31, 0x8000000a, 0x900f0001,
                                 1, 0xc00f0000, 0x90e40000, 1, 0xd00f0000, 0x90e40001, 0xffff};
    static const unsigned char corner[6] = {0, 1, 2, 2, 1, 3};
    D3DPRESENT_PARAMETERS present; IDirect3D9 *d3d; IDirect3DVertexBuffer9 *buffer, *second; IDirect3DIndexBuffer9 *index[2];
    IDirect3DVertexDeclaration9 *declaration; IDirect3DVertexShader9 *program; IDirect3DTexture9 *orange, *blue, *drawn, *large; IDirect3DSurface9 *surface;
    IDirect3D9 *(WINAPI *create)(UINT); void *bits; DWORD started;
    const HWND window = CreateWindowExA(0, "STATIC", "vertices", WS_POPUP | WS_VISIBLE, 0, 0, Size, Size, 0, 0, 0, 0);
    report = CreateFileA("C:\\SPARSE.TXT", GENERIC_WRITE, 0, 0, CREATE_ALWAYS, 0, 0);
    create = (void *)GetProcAddress(LoadLibraryA("D3D9.DLL"), "Direct3DCreate9");
    if (!create || !(d3d = create(D3D_SDK_VERSION))) { line("DirectX 9 missing"); ExitProcess(3); }
    memset(&present, 0, sizeof present);
    present.Windowed = TRUE; present.SwapEffect = D3DSWAPEFFECT_DISCARD; present.BackBufferFormat = D3DFMT_UNKNOWN;
    present.BackBufferWidth = present.BackBufferHeight = Size; present.hDeviceWindow = window;
    /* The depth buffer without a stencil. */
    present.EnableAutoDepthStencil = TRUE; present.AutoDepthStencilFormat = D3DFMT_D24X8;
    if (FAILED(IDirect3D9_CreateDevice(d3d, 0, D3DDEVTYPE_HAL, window, D3DCREATE_HARDWARE_VERTEXPROCESSING, &present, &dev)))
    {
        line("no D24X8");
        present.AutoDepthStencilFormat = D3DFMT_D16;
        check(IDirect3D9_CreateDevice(d3d, 0, D3DDEVTYPE_HAL, window, D3DCREATE_HARDWARE_VERTEXPROCESSING, &present, &dev), 1);
    }
    check(IDirect3DDevice9_CreateRenderTarget(dev, Size, Size, D3DFMT_A8R8G8B8, 0, 0, FALSE, &target, 0), 2);
    check(IDirect3DDevice9_CreateOffscreenPlainSurface(dev, Size, Size, D3DFMT_A8R8G8B8, D3DPOOL_SYSTEMMEM, &copy, 0), 3);
    check(IDirect3DDevice9_SetRenderTarget(dev, 0, target), 4);
    check(IDirect3DDevice9_CreateVertexBuffer(dev, (Vertices + 100) * sizeof(Vertex), 0, 0, D3DPOOL_MANAGED, &buffer, 0), 5);
    check(IDirect3DDevice9_CreateVertexBuffer(dev, (Vertices + 100) * sizeof(Vertex), 0, 0, D3DPOOL_MANAGED, &second, 0), 6);
    fill(buffer, 0, colours[0], colours[1]); fill(second, 100, colours[1], colours[0]);
    for (unsigned wide = 0; wide < 2; ++wide)
    {
        check(IDirect3DDevice9_CreateIndexBuffer(dev, 48, 0, wide ? D3DFMT_INDEX32 : D3DFMT_INDEX16, D3DPOOL_MANAGED, &index[wide], 0), 7);
        check(IDirect3DIndexBuffer9_Lock(index[wide], 0, 0, &bits, 0), 8);
        for (unsigned i = 0; i < 12; ++i)
        {
            const unsigned place = places[i / 6 * 4 + corner[i % 6]];
            if (wide) ((DWORD *)bits)[i] = place; else ((WORD *)bits)[i] = (WORD)place;
        }
        IDirect3DIndexBuffer9_Unlock(index[wide]);
    }
    check(IDirect3DDevice9_CreateVertexDeclaration(dev, elements, &declaration), 9);
    check(IDirect3DDevice9_CreateVertexShader(dev, code, &program), 10);
    IDirect3DDevice9_SetRenderState(dev, D3DRS_LIGHTING, FALSE);
    IDirect3DDevice9_SetRenderState(dev, D3DRS_ZENABLE, FALSE);
    IDirect3DDevice9_SetRenderState(dev, D3DRS_CULLMODE, D3DCULL_NONE);
    for (unsigned way = 0; way < 3; ++way)
        for (unsigned wide = 0; wide < 2; ++wide)
        {
            static const char *const ways[3] = {"fvf", "declaration", "shader"};
            char name[40];
            if (!way) check(IDirect3DDevice9_SetFVF(dev, D3DFVF_XYZ | D3DFVF_DIFFUSE | D3DFVF_TEX1), 11);
            else check(IDirect3DDevice9_SetVertexDeclaration(dev, declaration), 12);
            check(IDirect3DDevice9_SetVertexShader(dev, way == 2 ? program : 0), 13);
            check(IDirect3DDevice9_SetIndices(dev, index[wide]), 14);
            check(IDirect3DDevice9_SetTextureStageState(dev, 0, D3DTSS_COLOROP, D3DTOP_SELECTARG1), 15);
            check(IDirect3DDevice9_SetTextureStageState(dev, 0, D3DTSS_COLORARG1, D3DTA_DIFFUSE), 15);
            check(IDirect3DDevice9_SetStreamSource(dev, 0, buffer, 0, sizeof(Vertex)), 16);
            begin(); half(0, 0); half(0, 1); check(IDirect3DDevice9_EndScene(dev), 35);
            wsprintfA(name, "%s-%d", ways[way], wide ? 32 : 16); picture(name);
            /* Another buffer whose vertices begin a hundred further on. */
            check(IDirect3DDevice9_SetStreamSource(dev, 0, second, 0, sizeof(Vertex)), 16);
            begin(); half(100, 0); half(100, 1); check(IDirect3DDevice9_EndScene(dev), 35);
            wsprintfA(name, "%s-%d-base", ways[way], wide ? 32 : 16); picture(name);
        }
    /* New vertices between two draws of a scene. */
    check(IDirect3DDevice9_SetVertexShader(dev, 0), 13);
    check(IDirect3DDevice9_SetFVF(dev, D3DFVF_XYZ | D3DFVF_DIFFUSE | D3DFVF_TEX1), 11);
    begin(); half(100, 0); fill(second, 100, 0xffffffff, 0xffff00ff); half(100, 1); check(IDirect3DDevice9_EndScene(dev), 35);
    picture("changed");
    /* The textures of one draw after the other. */
    orange = texture(colours[0]); blue = texture(colours[1]);
    check(IDirect3DDevice9_SetStreamSource(dev, 0, buffer, 0, sizeof(Vertex)), 16);
    IDirect3DDevice9_SetTextureStageState(dev, 0, D3DTSS_COLORARG1, D3DTA_TEXTURE);
    begin();
    IDirect3DDevice9_SetTexture(dev, 0, (IDirect3DBaseTexture9 *)orange); half(0, 0); half(0, 1);
    IDirect3DDevice9_SetTexture(dev, 0, (IDirect3DBaseTexture9 *)blue); half(0, 1);
    check(IDirect3DDevice9_EndScene(dev), 35); picture("textures");
    /* The same texture with new contents between two draws. */
    {
        D3DLOCKED_RECT locked;
        begin(); half(0, 0);
        check(IDirect3DTexture9_LockRect(blue, 0, &locked, 0, 0), 22);
        for (unsigned y = 0; y < 4; ++y) for (unsigned x = 0; x < 4; ++x) ((DWORD *)((char *)locked.pBits + y * locked.Pitch))[x] = colours[0];
        IDirect3DTexture9_UnlockRect(blue, 0);
        half(0, 1); check(IDirect3DDevice9_EndScene(dev), 35); picture("new-contents");
    }
    /* A texture that is drawn into between two draws that show it. */
    check(IDirect3DDevice9_CreateTexture(dev, Size, Size, 1, D3DUSAGE_RENDERTARGET, D3DFMT_A8R8G8B8, D3DPOOL_DEFAULT, &drawn, 0), 23);
    check(IDirect3DTexture9_GetSurfaceLevel(drawn, 0, &surface), 24);
    check(IDirect3DDevice9_ColorFill(dev, surface, 0, colours[0]), 25);
    begin();
    IDirect3DDevice9_SetTexture(dev, 0, (IDirect3DBaseTexture9 *)drawn); half(0, 0);
    IDirect3DDevice9_SetTexture(dev, 0, 0);
    check(IDirect3DDevice9_SetRenderTarget(dev, 0, surface), 26);
    IDirect3DDevice9_SetTextureStageState(dev, 0, D3DTSS_COLORARG1, D3DTA_DIFFUSE);
    /* The blue half of the buffer covers the middle of the texture too. */
    check(IDirect3DDevice9_Clear(dev, 0, 0, D3DCLEAR_TARGET, colours[1], 0, 0), 27); half(0, 1);
    check(IDirect3DDevice9_SetRenderTarget(dev, 0, target), 28);
    IDirect3DDevice9_SetTextureStageState(dev, 0, D3DTSS_COLORARG1, D3DTA_TEXTURE);
    IDirect3DDevice9_SetTexture(dev, 0, (IDirect3DBaseTexture9 *)drawn); half(0, 1);
    check(IDirect3DDevice9_EndScene(dev), 35); picture("drawn-into");
    /* A target the depth buffer, which is not used, does not cover. */
    IDirect3DDevice9_SetTexture(dev, 0, 0);
    check(IDirect3DDevice9_CreateTexture(dev, Size * 4, Size * 4, 1, D3DUSAGE_RENDERTARGET, D3DFMT_A8R8G8B8, D3DPOOL_DEFAULT, &large, 0), 23);
    check(IDirect3DTexture9_GetSurfaceLevel(large, 0, &surface), 24);
    check(IDirect3DDevice9_ColorFill(dev, surface, 0, 0xffffffff), 25);
    begin();
    check(IDirect3DDevice9_SetRenderTarget(dev, 0, surface), 26);
    IDirect3DDevice9_SetTextureStageState(dev, 0, D3DTSS_COLORARG1, D3DTA_DIFFUSE);
    half(0, 0); half(0, 1);
    check(IDirect3DDevice9_SetRenderTarget(dev, 0, target), 28);
    IDirect3DDevice9_SetTextureStageState(dev, 0, D3DTSS_COLORARG1, D3DTA_TEXTURE);
    IDirect3DDevice9_SetTexture(dev, 0, (IDirect3DBaseTexture9 *)large); half(0, 0); half(0, 1);
    check(IDirect3DDevice9_EndScene(dev), 35); picture("small-depth");
    /* How long many of these draws take; for reading, not for passing. */
    IDirect3DDevice9_SetTexture(dev, 0, 0);
    IDirect3DDevice9_SetTextureStageState(dev, 0, D3DTSS_COLORARG1, D3DTA_DIFFUSE);
    check(IDirect3DDevice9_SetVertexDeclaration(dev, declaration), 12);
    check(IDirect3DDevice9_SetVertexShader(dev, program), 13);
    begin(); started = GetTickCount();
    for (unsigned i = 0; i < Draws; ++i) half(0, i & 1);
    check(IDirect3DDevice9_EndScene(dev), 35); picture("many");
    line("time %u draws %u ms", Draws, GetTickCount() - started);
    line("end");
    CloseHandle(report); ExitProcess(0);
}

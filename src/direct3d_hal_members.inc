// SPDX-License-Identifier: GPL-2.0-or-later
// What src/direct3d_hal.inc defines in the class of a display driver.
    struct HalVertexShader;   // a declared vertex shader of the DirectX 8 driver model
    struct HalElement;        // one element of a vertex layout
    struct HalDeclaration9;   // a vertex declaration of the DirectX 9 driver model
    struct HalSurface;    // one surface DDRAW named through CreateSurfaceEx
    struct HalContext;    // one Direct3D context
    struct HalPlane;      // a surface as a blit reads or writes it
    HalSurface *HalSurfaceByLcl(unsigned lcl);
    HalSurface *HalSurfaceByHandle(unsigned handle, bool buffer = false, unsigned local = 0);
    bool HalBufferBytes(unsigned lcl, unsigned &address, unsigned &size);
    unsigned HalMipLevel(unsigned lcl, unsigned level);
    unsigned HalVolumeSlices(unsigned lcl);
    void HalVolumeBlt(unsigned dest_handle, unsigned source_handle, const int *point, const int *box);
    bool HalBlt9(unsigned source, const int *source_rect, unsigned source_level, unsigned dest, const int *dest_rect,
                 unsigned dest_level, bool fill, unsigned color);
    void HalCreatePixelShader(HalContext &, unsigned handle, const unsigned char *code, unsigned bytes);
    void HalDeletePixelShader(HalContext &, unsigned handle);
    void HalSetPixelShader(HalContext &, unsigned handle);
    void HalCreateVertexShader(HalContext &, unsigned handle, const unsigned char *declaration, unsigned declaration_bytes,
                               const unsigned char *code, unsigned code_bytes);
    void HalDeleteVertexShader(HalContext &, unsigned handle);
    void HalSetVertexShader(HalContext &, unsigned handle);
    const HalVertexShader *HalVertexShaderOf(HalContext &);
    const HalVertexShader *HalVertexShaderOf(HalContext &, unsigned handle);
    unsigned HalElementsOf(const HalVertexShader &, HalElement *elements);
    bool HalGatherInputs(HalContext &, const HalElement *elements, unsigned count, unsigned offset, unsigned range,
                         const unsigned *rows, unsigned row_count, unsigned vertex_base, unsigned &slots);
    bool HalPackDeclaration(const HalElement *elements, unsigned count, bool pretransformed, unsigned vertices, unsigned slots,
                            unsigned &fvf, unsigned &stride);
    void HalCreateDeclaration9(HalContext &, unsigned handle, const unsigned char *data, unsigned count);
    void HalDeleteDeclaration9(HalContext &, unsigned handle);
    const HalDeclaration9 *HalDeclaration9Of(HalContext &);
    unsigned HalMapFunction(const HalDeclaration9 &, const HalVertexShader &function, HalElement *layout);
    unsigned HalMapFixedFunction(const HalDeclaration9 &, HalElement *layout, bool &pretransformed);
    HalContext *HalContextOf(unsigned handle);
    bool HalBeginBatch(HalContext &);
    bool HalBindTextures(HalContext &);
    void HalRecord(HalContext &, unsigned key);
    void HalCubeFaces(unsigned lcl, unsigned stage, Gpu::Surface &view);
    void HalSetRenderState(HalContext &, unsigned state, unsigned value, unsigned rstates);
    void HalSetStageState(HalContext &, unsigned stage, unsigned state, unsigned value);
    void HalStateSet(HalContext &, unsigned operation, unsigned handle, unsigned rstates);
    void HalRegisterSurface(unsigned lcl, unsigned local, unsigned depth, bool evict = true);
    struct HalKeep { unsigned handle, keep; };
    unsigned HalChainHandles(unsigned lcl, unsigned depth, HalKeep *list, unsigned count, unsigned capacity);
    void HalForgetSurface(unsigned lcl);
    unsigned HalRegisterShadow(unsigned lcl, unsigned local, unsigned depth);
    HalSurface *HalShadowByHandle(unsigned handle);
    void HalEvictHandle(unsigned handle, unsigned keep);
    void HalEvictHandles(const HalKeep *list, unsigned count);
    bool HalRuntime8(unsigned local);              // each driver has its own
    bool HalTransientSurface(unsigned lcl);
    bool HalSurfaceView(unsigned lcl, Gpu::Surface &view);
    unsigned HalCanCreateSurface(unsigned data);
    unsigned HalBlt(unsigned data);
    void HalSync(const unsigned char *bits, bool will_write);
    void HalShowIfVisible(HalContext &);
    void HalTextureBlt(unsigned dest_handle, unsigned source_handle, const int *point, const int *rect);
    bool HalPlaneOf(unsigned lcl, HalPlane &plane);
    bool HalCopyBlocks(const HalPlane &d, const HalPlane &s, const int *rect, int x, int y);
    unsigned HalCreateSurface(unsigned data);
    unsigned HalGetDriverInfo(unsigned data);
    unsigned HalDriverInfo2(unsigned out, unsigned expected);
    unsigned HalContextCreate(unsigned data);
    void HalOfferFormats(unsigned interface_version);   // this one too
    unsigned HalDrawPrimitives2(unsigned data);
    unsigned HalClear2(unsigned data);
    void HalFillTables();

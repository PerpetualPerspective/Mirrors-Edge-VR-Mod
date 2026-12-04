// StereoOcclusion, draw side: called at the top of each draw hook while an occlusion query is open
// (see OverrideOcclusion in d3d9.cpp for the why).
//
// In stereo, a draw inside an occlusion query is one of the engine's bounding boxes. Either
//   - the answer is going to be forced to "visible" anyway (override mode): the box is skipped
//     outright if it writes nothing - no colour, no depth, no stencil - since drawing it buys
//     nothing; that alone was 480-750 draws a frame;
//   - or it is split per eye like the rest of the scene, so the query counts what either eye
//     can see;
//   - or it cannot be split (not the scene matrix, not the scene target, a mono frame): the
//     query is marked tainted and its answer forced to "visible", and the draw goes on as before.
template<class FN> static bool OcclusionQueryDraw(IDirect3DDevice9* dev, FN issue, HRESULT* out)
{
    if (!g_occOpen || g_inDupDraw) return false;
    if (InterlockedCompareExchange(&g_dupDraws, 0, 0) == 0) return false;   // mono: untouched
    if (OverrideOcclusion()) {
        DWORD color = 1, zwrite = 1, stencil = 1;
        if (SUCCEEDED(dev->GetRenderState(D3DRS_COLORWRITEENABLE, &color)) && !color &&
            SUCCEEDED(dev->GetRenderState(D3DRS_ZWRITEENABLE, &zwrite)) && !zwrite &&
            SUCCEEDED(dev->GetRenderState(D3DRS_STENCILENABLE, &stencil)) && !stencil) {
            ++g_occBoxesSkipped;
            *out = D3D_OK;
            return true;
        }
        return false;
    }
    if (ShouldDuplicate() && WorldUPUsesSceneTransform(dev)) {
        ++g_occBoxesStereo;
        *out = DuplicateDraw(dev, issue);
        return true;
    }
    g_occOpenTainted = true;
    ++g_occBoxesTainted;
    return false;
}

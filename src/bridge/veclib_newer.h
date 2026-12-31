/* vDSP from Mac OS X 10.7 on */
BRIDGE(v_vDSP_DCT_CreateSetup) { const void *setup = vDSP_DCT_CreateSetup(handle_host(A(c, 0)), A(c, 1), (int)A(c, 2)); R32(c, setup ? handle_for_opaque((void *)setup) : 0); }
BRIDGE(v_vDSP_DCT_Execute) { if (!A(c, 0)) return; vDSP_DCT_Execute(handle_host(A(c, 0)), gp(A(c, 1)), gp(A(c, 2))); }
BRIDGE(v_vDSP_DFT_CreateSetup) { const void *setup = vDSP_DFT_CreateSetup(handle_host(A(c, 0)), A(c, 1)); R32(c, setup ? handle_for_opaque((void *)setup) : 0); }
BRIDGE(v_vDSP_DFT_DestroySetup) { if (!handle_host(A(c, 0))) return; handle_detach(A(c, 0)); vDSP_DFT_DestroySetup(handle_host(A(c, 0))); handle_drop(A(c, 0)); }
BRIDGE(v_vDSP_DFT_DestroySetupD) { if (!handle_host(A(c, 0))) return; handle_detach(A(c, 0)); vDSP_DFT_DestroySetupD(handle_host(A(c, 0))); handle_drop(A(c, 0)); }
BRIDGE(v_vDSP_DFT_Execute) { if (!A(c, 0)) return; vDSP_DFT_Execute(handle_host(A(c, 0)), gp(A(c, 1)), gp(A(c, 2)), gp(A(c, 3)), gp(A(c, 4))); }
BRIDGE(v_vDSP_DFT_ExecuteD) { if (!A(c, 0)) return; vDSP_DFT_ExecuteD(handle_host(A(c, 0)), gp(A(c, 1)), gp(A(c, 2)), gp(A(c, 3)), gp(A(c, 4))); }
BRIDGE(v_vDSP_DFT_zop) { if (!A(c, 0)) return; vDSP_DFT_zop(handle_host(A(c, 0)), gp(A(c, 1)), gp(A(c, 2)), stride(A(c, 3)), gp(A(c, 4)), gp(A(c, 5)), stride(A(c, 6)), (int)A(c, 7)); }
BRIDGE(v_vDSP_DFT_zop_CreateSetup) { const void *setup = vDSP_DFT_zop_CreateSetup(handle_host(A(c, 0)), A(c, 1), (int)A(c, 2)); R32(c, setup ? handle_for_opaque((void *)setup) : 0); }
BRIDGE(v_vDSP_DFT_zop_CreateSetupD) { const void *setup = vDSP_DFT_zop_CreateSetupD(handle_host(A(c, 0)), A(c, 1), (int)A(c, 2)); R32(c, setup ? handle_for_opaque((void *)setup) : 0); }
BRIDGE(v_vDSP_DFT_zrop_CreateSetup) { const void *setup = vDSP_DFT_zrop_CreateSetup(handle_host(A(c, 0)), A(c, 1), (int)A(c, 2)); R32(c, setup ? handle_for_opaque((void *)setup) : 0); }
BRIDGE(v_vDSP_DFT_zrop_CreateSetupD) { const void *setup = vDSP_DFT_zrop_CreateSetupD(handle_host(A(c, 0)), A(c, 1), (int)A(c, 2)); R32(c, setup ? handle_for_opaque((void *)setup) : 0); }
BRIDGE(v_vDSP_FFT16_copv) { vDSP_FFT16_copv(gp(A(c, 0)), gp(A(c, 1)), (int)A(c, 2)); }
BRIDGE(v_vDSP_FFT16_zopv) { vDSP_FFT16_zopv(gp(A(c, 0)), gp(A(c, 1)), gp(A(c, 2)), gp(A(c, 3)), (int)A(c, 4)); }
BRIDGE(v_vDSP_FFT32_copv) { vDSP_FFT32_copv(gp(A(c, 0)), gp(A(c, 1)), (int)A(c, 2)); }
BRIDGE(v_vDSP_FFT32_zopv) { vDSP_FFT32_zopv(gp(A(c, 0)), gp(A(c, 1)), gp(A(c, 2)), gp(A(c, 3)), (int)A(c, 4)); }
BRIDGE(v_vDSP_biquad) { if (!A(c, 0)) return; vDSP_biquad(handle_host(A(c, 0)), gp(A(c, 1)), gp(A(c, 2)), stride(A(c, 3)), gp(A(c, 4)), stride(A(c, 5)), A(c, 6)); }
BRIDGE(v_vDSP_biquadD) { if (!A(c, 0)) return; vDSP_biquadD(handle_host(A(c, 0)), gp(A(c, 1)), gp(A(c, 2)), stride(A(c, 3)), gp(A(c, 4)), stride(A(c, 5)), A(c, 6)); }
BRIDGE(v_vDSP_biquad_CreateSetup) { const void *setup = vDSP_biquad_CreateSetup(gp(A(c, 0)), A(c, 1)); R32(c, setup ? handle_for_opaque((void *)setup) : 0); }
BRIDGE(v_vDSP_biquad_CreateSetupD) { const void *setup = vDSP_biquad_CreateSetupD(gp(A(c, 0)), A(c, 1)); R32(c, setup ? handle_for_opaque((void *)setup) : 0); }
BRIDGE(v_vDSP_biquad_DestroySetup) { if (!handle_host(A(c, 0))) return; handle_detach(A(c, 0)); vDSP_biquad_DestroySetup(handle_host(A(c, 0))); handle_drop(A(c, 0)); }
BRIDGE(v_vDSP_biquad_DestroySetupD) { if (!handle_host(A(c, 0))) return; handle_detach(A(c, 0)); vDSP_biquad_DestroySetupD(handle_host(A(c, 0))); handle_drop(A(c, 0)); }
BRIDGE(v_vDSP_distancesq) { vDSP_distancesq(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), stride(A(c, 3)), gp(A(c, 4)), A(c, 5)); }
BRIDGE(v_vDSP_distancesqD) { vDSP_distancesqD(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), stride(A(c, 3)), gp(A(c, 4)), A(c, 5)); }
BRIDGE(v_vDSP_dotpr2) { vDSP_dotpr2(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), stride(A(c, 3)), gp(A(c, 4)), stride(A(c, 5)), gp(A(c, 6)), gp(A(c, 7)), A(c, 8)); }
BRIDGE(v_vDSP_dotpr2D) { vDSP_dotpr2D(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), stride(A(c, 3)), gp(A(c, 4)), stride(A(c, 5)), gp(A(c, 6)), gp(A(c, 7)), A(c, 8)); }
BRIDGE(v_vDSP_dotpr2_s1_15) { vDSP_dotpr2_s1_15(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), stride(A(c, 3)), gp(A(c, 4)), stride(A(c, 5)), gp(A(c, 6)), gp(A(c, 7)), A(c, 8)); }
BRIDGE(v_vDSP_dotpr2_s8_24) { vDSP_dotpr2_s8_24(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), stride(A(c, 3)), gp(A(c, 4)), stride(A(c, 5)), gp(A(c, 6)), gp(A(c, 7)), A(c, 8)); }
BRIDGE(v_vDSP_dotpr_s1_15) { vDSP_dotpr_s1_15(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), stride(A(c, 3)), gp(A(c, 4)), A(c, 5)); }
BRIDGE(v_vDSP_dotpr_s8_24) { vDSP_dotpr_s8_24(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), stride(A(c, 3)), gp(A(c, 4)), A(c, 5)); }
BRIDGE(v_vDSP_normalize) { vDSP_normalize(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), stride(A(c, 3)), gp(A(c, 4)), gp(A(c, 5)), A(c, 6)); }
BRIDGE(v_vDSP_normalizeD) { vDSP_normalizeD(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), stride(A(c, 3)), gp(A(c, 4)), gp(A(c, 5)), A(c, 6)); }
BRIDGE(v_vDSP_sve_svesq) { vDSP_sve_svesq(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), gp(A(c, 3)), A(c, 4)); }
BRIDGE(v_vDSP_sve_svesqD) { vDSP_sve_svesqD(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), gp(A(c, 3)), A(c, 4)); }
BRIDGE(v_vDSP_vaddi) { vDSP_vaddi(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), stride(A(c, 3)), gp(A(c, 4)), stride(A(c, 5)), A(c, 6)); }
BRIDGE(v_vDSP_vaddsub) { vDSP_vaddsub(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), stride(A(c, 3)), gp(A(c, 4)), stride(A(c, 5)), gp(A(c, 6)), stride(A(c, 7)), A(c, 8)); }
BRIDGE(v_vDSP_vaddsubD) { vDSP_vaddsubD(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), stride(A(c, 3)), gp(A(c, 4)), stride(A(c, 5)), gp(A(c, 6)), stride(A(c, 7)), A(c, 8)); }
BRIDGE(v_vDSP_vflt24) { vDSP_vflt24(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), stride(A(c, 3)), A(c, 4)); }
BRIDGE(v_vDSP_vfltsm24) { vDSP_vfltsm24(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), gp(A(c, 3)), stride(A(c, 4)), A(c, 5)); }
BRIDGE(v_vDSP_vfltsmu24) { vDSP_vfltsmu24(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), gp(A(c, 3)), stride(A(c, 4)), A(c, 5)); }
BRIDGE(v_vDSP_vfltu24) { vDSP_vfltu24(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), stride(A(c, 3)), A(c, 4)); }
BRIDGE(v_vDSP_vrampmul) { vDSP_vrampmul(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), gp(A(c, 3)), gp(A(c, 4)), stride(A(c, 5)), A(c, 6)); }
BRIDGE(v_vDSP_vrampmul2) { vDSP_vrampmul2(gp(A(c, 0)), gp(A(c, 1)), stride(A(c, 2)), gp(A(c, 3)), gp(A(c, 4)), gp(A(c, 5)), gp(A(c, 6)), stride(A(c, 7)), A(c, 8)); }
BRIDGE(v_vDSP_vrampmul2D) { vDSP_vrampmul2D(gp(A(c, 0)), gp(A(c, 1)), stride(A(c, 2)), gp(A(c, 3)), gp(A(c, 4)), gp(A(c, 5)), gp(A(c, 6)), stride(A(c, 7)), A(c, 8)); }
BRIDGE(v_vDSP_vrampmul2_s1_15) { vDSP_vrampmul2_s1_15(gp(A(c, 0)), gp(A(c, 1)), stride(A(c, 2)), gp(A(c, 3)), gp(A(c, 4)), gp(A(c, 5)), gp(A(c, 6)), stride(A(c, 7)), A(c, 8)); }
BRIDGE(v_vDSP_vrampmul2_s8_24) { vDSP_vrampmul2_s8_24(gp(A(c, 0)), gp(A(c, 1)), stride(A(c, 2)), gp(A(c, 3)), gp(A(c, 4)), gp(A(c, 5)), gp(A(c, 6)), stride(A(c, 7)), A(c, 8)); }
BRIDGE(v_vDSP_vrampmulD) { vDSP_vrampmulD(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), gp(A(c, 3)), gp(A(c, 4)), stride(A(c, 5)), A(c, 6)); }
BRIDGE(v_vDSP_vrampmul_s1_15) { vDSP_vrampmul_s1_15(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), gp(A(c, 3)), gp(A(c, 4)), stride(A(c, 5)), A(c, 6)); }
BRIDGE(v_vDSP_vrampmul_s8_24) { vDSP_vrampmul_s8_24(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), gp(A(c, 3)), gp(A(c, 4)), stride(A(c, 5)), A(c, 6)); }
BRIDGE(v_vDSP_vrampmuladd) { vDSP_vrampmuladd(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), gp(A(c, 3)), gp(A(c, 4)), stride(A(c, 5)), A(c, 6)); }
BRIDGE(v_vDSP_vrampmuladd2) { vDSP_vrampmuladd2(gp(A(c, 0)), gp(A(c, 1)), stride(A(c, 2)), gp(A(c, 3)), gp(A(c, 4)), gp(A(c, 5)), gp(A(c, 6)), stride(A(c, 7)), A(c, 8)); }
BRIDGE(v_vDSP_vrampmuladd2D) { vDSP_vrampmuladd2D(gp(A(c, 0)), gp(A(c, 1)), stride(A(c, 2)), gp(A(c, 3)), gp(A(c, 4)), gp(A(c, 5)), gp(A(c, 6)), stride(A(c, 7)), A(c, 8)); }
BRIDGE(v_vDSP_vrampmuladd2_s1_15) { vDSP_vrampmuladd2_s1_15(gp(A(c, 0)), gp(A(c, 1)), stride(A(c, 2)), gp(A(c, 3)), gp(A(c, 4)), gp(A(c, 5)), gp(A(c, 6)), stride(A(c, 7)), A(c, 8)); }
BRIDGE(v_vDSP_vrampmuladd2_s8_24) { vDSP_vrampmuladd2_s8_24(gp(A(c, 0)), gp(A(c, 1)), stride(A(c, 2)), gp(A(c, 3)), gp(A(c, 4)), gp(A(c, 5)), gp(A(c, 6)), stride(A(c, 7)), A(c, 8)); }
BRIDGE(v_vDSP_vrampmuladdD) { vDSP_vrampmuladdD(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), gp(A(c, 3)), gp(A(c, 4)), stride(A(c, 5)), A(c, 6)); }
BRIDGE(v_vDSP_vrampmuladd_s1_15) { vDSP_vrampmuladd_s1_15(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), gp(A(c, 3)), gp(A(c, 4)), stride(A(c, 5)), A(c, 6)); }
BRIDGE(v_vDSP_vrampmuladd_s8_24) { vDSP_vrampmuladd_s8_24(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), gp(A(c, 3)), gp(A(c, 4)), stride(A(c, 5)), A(c, 6)); }
BRIDGE(v_vDSP_vsmfix24) { vDSP_vsmfix24(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), gp(A(c, 3)), stride(A(c, 4)), A(c, 5)); }
BRIDGE(v_vDSP_vsmfixu24) { vDSP_vsmfixu24(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), gp(A(c, 3)), stride(A(c, 4)), A(c, 5)); }
BRIDGE(v_vDSP_vsmsma) { vDSP_vsmsma(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), gp(A(c, 3)), stride(A(c, 4)), gp(A(c, 5)), gp(A(c, 6)), stride(A(c, 7)), A(c, 8)); }
BRIDGE(v_vDSP_vsmsmaD) { vDSP_vsmsmaD(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), gp(A(c, 3)), stride(A(c, 4)), gp(A(c, 5)), gp(A(c, 6)), stride(A(c, 7)), A(c, 8)); }
BRIDGE(v_vDSP_vswmax) { vDSP_vswmax(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), stride(A(c, 3)), A(c, 4), A(c, 5)); }
BRIDGE(v_vDSP_vswmaxD) { vDSP_vswmaxD(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), stride(A(c, 3)), A(c, 4), A(c, 5)); }
BRIDGE(v_vDSP_zvma) { DSPSplitComplex p0 = split(A(c, 0)); DSPSplitComplex p2 = split(A(c, 2)); DSPSplitComplex p4 = split(A(c, 4)); DSPSplitComplex p6 = split(A(c, 6)); vDSP_zvma(&p0, stride(A(c, 1)), &p2, stride(A(c, 3)), &p4, stride(A(c, 5)), &p6, stride(A(c, 7)), A(c, 8)); }
BRIDGE(v_vDSP_zvmaD) { DSPDoubleSplitComplex p0 = split_double(A(c, 0)); DSPDoubleSplitComplex p2 = split_double(A(c, 2)); DSPDoubleSplitComplex p4 = split_double(A(c, 4)); DSPDoubleSplitComplex p6 = split_double(A(c, 6)); vDSP_zvmaD(&p0, stride(A(c, 1)), &p2, stride(A(c, 3)), &p4, stride(A(c, 5)), &p6, stride(A(c, 7)), A(c, 8)); }
BRIDGE(v_vDSP_zvmmaa) { DSPSplitComplex p0 = split(A(c, 0)); DSPSplitComplex p2 = split(A(c, 2)); DSPSplitComplex p4 = split(A(c, 4)); DSPSplitComplex p6 = split(A(c, 6)); DSPSplitComplex p8 = split(A(c, 8)); DSPSplitComplex p10 = split(A(c, 10)); vDSP_zvmmaa(&p0, stride(A(c, 1)), &p2, stride(A(c, 3)), &p4, stride(A(c, 5)), &p6, stride(A(c, 7)), &p8, stride(A(c, 9)), &p10, stride(A(c, 11)), A(c, 12)); }
BRIDGE(v_vDSP_zvmmaaD) { DSPDoubleSplitComplex p0 = split_double(A(c, 0)); DSPDoubleSplitComplex p2 = split_double(A(c, 2)); DSPDoubleSplitComplex p4 = split_double(A(c, 4)); DSPDoubleSplitComplex p6 = split_double(A(c, 6)); DSPDoubleSplitComplex p8 = split_double(A(c, 8)); DSPDoubleSplitComplex p10 = split_double(A(c, 10)); vDSP_zvmmaaD(&p0, stride(A(c, 1)), &p2, stride(A(c, 3)), &p4, stride(A(c, 5)), &p6, stride(A(c, 7)), &p8, stride(A(c, 9)), &p10, stride(A(c, 11)), A(c, 12)); }
/* vForce from Mac OS X 10.7 on */
BRIDGE(v_vvcbrt) { vvcbrt(gp(A(c, 0)), gp(A(c, 1)), gp(A(c, 2))); }
BRIDGE(v_vvcbrtf) { vvcbrtf(gp(A(c, 0)), gp(A(c, 1)), gp(A(c, 2))); }
BRIDGE(v_vvcopysign) { vvcopysign(gp(A(c, 0)), gp(A(c, 1)), gp(A(c, 2)), gp(A(c, 3))); }
BRIDGE(v_vvcospi) { vvcospi(gp(A(c, 0)), gp(A(c, 1)), gp(A(c, 2))); }
BRIDGE(v_vvcospif) { vvcospif(gp(A(c, 0)), gp(A(c, 1)), gp(A(c, 2))); }
BRIDGE(v_vvexp2) { vvexp2(gp(A(c, 0)), gp(A(c, 1)), gp(A(c, 2))); }
BRIDGE(v_vvexp2f) { vvexp2f(gp(A(c, 0)), gp(A(c, 1)), gp(A(c, 2))); }
BRIDGE(v_vvexpm1) { vvexpm1(gp(A(c, 0)), gp(A(c, 1)), gp(A(c, 2))); }
BRIDGE(v_vvfabs) { vvfabs(gp(A(c, 0)), gp(A(c, 1)), gp(A(c, 2))); }
BRIDGE(v_vvfabsf) { vvfabsf(gp(A(c, 0)), gp(A(c, 1)), gp(A(c, 2))); }
BRIDGE(v_vvfmod) { vvfmod(gp(A(c, 0)), gp(A(c, 1)), gp(A(c, 2)), gp(A(c, 3))); }
BRIDGE(v_vvlog1p) { vvlog1p(gp(A(c, 0)), gp(A(c, 1)), gp(A(c, 2))); }
BRIDGE(v_vvlog2) { vvlog2(gp(A(c, 0)), gp(A(c, 1)), gp(A(c, 2))); }
BRIDGE(v_vvlog2f) { vvlog2f(gp(A(c, 0)), gp(A(c, 1)), gp(A(c, 2))); }
BRIDGE(v_vvlogb) { vvlogb(gp(A(c, 0)), gp(A(c, 1)), gp(A(c, 2))); }
BRIDGE(v_vvnextafter) { vvnextafter(gp(A(c, 0)), gp(A(c, 1)), gp(A(c, 2)), gp(A(c, 3))); }
BRIDGE(v_vvpows) { vvpows(gp(A(c, 0)), gp(A(c, 1)), gp(A(c, 2)), gp(A(c, 3))); }
BRIDGE(v_vvpowsf) { vvpowsf(gp(A(c, 0)), gp(A(c, 1)), gp(A(c, 2)), gp(A(c, 3))); }
BRIDGE(v_vvremainder) { vvremainder(gp(A(c, 0)), gp(A(c, 1)), gp(A(c, 2)), gp(A(c, 3))); }
BRIDGE(v_vvsinpi) { vvsinpi(gp(A(c, 0)), gp(A(c, 1)), gp(A(c, 2))); }
BRIDGE(v_vvsinpif) { vvsinpif(gp(A(c, 0)), gp(A(c, 1)), gp(A(c, 2))); }
BRIDGE(v_vvtanpi) { vvtanpi(gp(A(c, 0)), gp(A(c, 1)), gp(A(c, 2))); }
BRIDGE(v_vvtanpif) { vvtanpif(gp(A(c, 0)), gp(A(c, 1)), gp(A(c, 2))); }

static const struct bridge_def newer[] = {
    BFN("_vDSP_DCT_CreateSetup", v_vDSP_DCT_CreateSetup),
    BFN("_vDSP_DCT_Execute", v_vDSP_DCT_Execute),
    BFN("_vDSP_DFT_CreateSetup", v_vDSP_DFT_CreateSetup),
    BFN("_vDSP_DFT_DestroySetup", v_vDSP_DFT_DestroySetup),
    BFN("_vDSP_DFT_DestroySetupD", v_vDSP_DFT_DestroySetupD),
    BFN("_vDSP_DFT_Execute", v_vDSP_DFT_Execute),
    BFN("_vDSP_DFT_ExecuteD", v_vDSP_DFT_ExecuteD),
    BFN("_vDSP_DFT_zop", v_vDSP_DFT_zop),
    BFN("_vDSP_DFT_zop_CreateSetup", v_vDSP_DFT_zop_CreateSetup),
    BFN("_vDSP_DFT_zop_CreateSetupD", v_vDSP_DFT_zop_CreateSetupD),
    BFN("_vDSP_DFT_zrop_CreateSetup", v_vDSP_DFT_zrop_CreateSetup),
    BFN("_vDSP_DFT_zrop_CreateSetupD", v_vDSP_DFT_zrop_CreateSetupD),
    BFN("_vDSP_FFT16_copv", v_vDSP_FFT16_copv),
    BFN("_vDSP_FFT16_zopv", v_vDSP_FFT16_zopv),
    BFN("_vDSP_FFT32_copv", v_vDSP_FFT32_copv),
    BFN("_vDSP_FFT32_zopv", v_vDSP_FFT32_zopv),
    BFN("_vDSP_biquad", v_vDSP_biquad),
    BFN("_vDSP_biquadD", v_vDSP_biquadD),
    BFN("_vDSP_biquad_CreateSetup", v_vDSP_biquad_CreateSetup),
    BFN("_vDSP_biquad_CreateSetupD", v_vDSP_biquad_CreateSetupD),
    BFN("_vDSP_biquad_DestroySetup", v_vDSP_biquad_DestroySetup),
    BFN("_vDSP_biquad_DestroySetupD", v_vDSP_biquad_DestroySetupD),
    BFN("_vDSP_distancesq", v_vDSP_distancesq),
    BFN("_vDSP_distancesqD", v_vDSP_distancesqD),
    BFN("_vDSP_dotpr2", v_vDSP_dotpr2),
    BFN("_vDSP_dotpr2D", v_vDSP_dotpr2D),
    BFN("_vDSP_dotpr2_s1_15", v_vDSP_dotpr2_s1_15),
    BFN("_vDSP_dotpr2_s8_24", v_vDSP_dotpr2_s8_24),
    BFN("_vDSP_dotpr_s1_15", v_vDSP_dotpr_s1_15),
    BFN("_vDSP_dotpr_s8_24", v_vDSP_dotpr_s8_24),
    BFN("_vDSP_normalize", v_vDSP_normalize),
    BFN("_vDSP_normalizeD", v_vDSP_normalizeD),
    BFN("_vDSP_sve_svesq", v_vDSP_sve_svesq),
    BFN("_vDSP_sve_svesqD", v_vDSP_sve_svesqD),
    BFN("_vDSP_vaddi", v_vDSP_vaddi),
    BFN("_vDSP_vaddsub", v_vDSP_vaddsub),
    BFN("_vDSP_vaddsubD", v_vDSP_vaddsubD),
    BFN("_vDSP_vflt24", v_vDSP_vflt24),
    BFN("_vDSP_vfltsm24", v_vDSP_vfltsm24),
    BFN("_vDSP_vfltsmu24", v_vDSP_vfltsmu24),
    BFN("_vDSP_vfltu24", v_vDSP_vfltu24),
    BFN("_vDSP_vrampmul", v_vDSP_vrampmul),
    BFN("_vDSP_vrampmul2", v_vDSP_vrampmul2),
    BFN("_vDSP_vrampmul2D", v_vDSP_vrampmul2D),
    BFN("_vDSP_vrampmul2_s1_15", v_vDSP_vrampmul2_s1_15),
    BFN("_vDSP_vrampmul2_s8_24", v_vDSP_vrampmul2_s8_24),
    BFN("_vDSP_vrampmulD", v_vDSP_vrampmulD),
    BFN("_vDSP_vrampmul_s1_15", v_vDSP_vrampmul_s1_15),
    BFN("_vDSP_vrampmul_s8_24", v_vDSP_vrampmul_s8_24),
    BFN("_vDSP_vrampmuladd", v_vDSP_vrampmuladd),
    BFN("_vDSP_vrampmuladd2", v_vDSP_vrampmuladd2),
    BFN("_vDSP_vrampmuladd2D", v_vDSP_vrampmuladd2D),
    BFN("_vDSP_vrampmuladd2_s1_15", v_vDSP_vrampmuladd2_s1_15),
    BFN("_vDSP_vrampmuladd2_s8_24", v_vDSP_vrampmuladd2_s8_24),
    BFN("_vDSP_vrampmuladdD", v_vDSP_vrampmuladdD),
    BFN("_vDSP_vrampmuladd_s1_15", v_vDSP_vrampmuladd_s1_15),
    BFN("_vDSP_vrampmuladd_s8_24", v_vDSP_vrampmuladd_s8_24),
    BFN("_vDSP_vsmfix24", v_vDSP_vsmfix24),
    BFN("_vDSP_vsmfixu24", v_vDSP_vsmfixu24),
    BFN("_vDSP_vsmsma", v_vDSP_vsmsma),
    BFN("_vDSP_vsmsmaD", v_vDSP_vsmsmaD),
    BFN("_vDSP_vswmax", v_vDSP_vswmax),
    BFN("_vDSP_vswmaxD", v_vDSP_vswmaxD),
    BFN("_vDSP_zvma", v_vDSP_zvma),
    BFN("_vDSP_zvmaD", v_vDSP_zvmaD),
    BFN("_vDSP_zvmmaa", v_vDSP_zvmmaa),
    BFN("_vDSP_zvmmaaD", v_vDSP_zvmmaaD),
    BFN("_vvcbrt", v_vvcbrt),
    BFN("_vvcbrtf", v_vvcbrtf),
    BFN("_vvcopysign", v_vvcopysign),
    BFN("_vvcospi", v_vvcospi),
    BFN("_vvcospif", v_vvcospif),
    BFN("_vvexp2", v_vvexp2),
    BFN("_vvexp2f", v_vvexp2f),
    BFN("_vvexpm1", v_vvexpm1),
    BFN("_vvfabs", v_vvfabs),
    BFN("_vvfabsf", v_vvfabsf),
    BFN("_vvfmod", v_vvfmod),
    BFN("_vvlog1p", v_vvlog1p),
    BFN("_vvlog2", v_vvlog2),
    BFN("_vvlog2f", v_vvlog2f),
    BFN("_vvlogb", v_vvlogb),
    BFN("_vvnextafter", v_vvnextafter),
    BFN("_vvpows", v_vvpows),
    BFN("_vvpowsf", v_vvpowsf),
    BFN("_vvremainder", v_vvremainder),
    BFN("_vvsinpi", v_vvsinpi),
    BFN("_vvsinpif", v_vvsinpif),
    BFN("_vvtanpi", v_vvtanpi),
    BFN("_vvtanpif", v_vvtanpif),
};

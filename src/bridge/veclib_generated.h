/* made by tools/gen_veclib.py */
BRIDGE(v_catlas_caxpby) { catlas_caxpby((int)A(c, 0), gp(A(c, 1)), gp(A(c, 2)), (int)A(c, 3), gp(A(c, 4)), gp(A(c, 5)), (int)A(c, 6)); }
BRIDGE(v_catlas_cset) { catlas_cset((int)A(c, 0), gp(A(c, 1)), gp(A(c, 2)), (int)A(c, 3)); }
BRIDGE(v_catlas_daxpby) { catlas_daxpby((int)A(c, 0), AD(c, 1), gp(A(c, 3)), (int)A(c, 4), AD(c, 5), gp(A(c, 7)), (int)A(c, 8)); }
BRIDGE(v_catlas_dset) { catlas_dset((int)A(c, 0), AD(c, 1), gp(A(c, 3)), (int)A(c, 4)); }
BRIDGE(v_catlas_saxpby) { catlas_saxpby((int)A(c, 0), AF(c, 1), gp(A(c, 2)), (int)A(c, 3), AF(c, 4), gp(A(c, 5)), (int)A(c, 6)); }
BRIDGE(v_catlas_sset) { catlas_sset((int)A(c, 0), AF(c, 1), gp(A(c, 2)), (int)A(c, 3)); }
BRIDGE(v_catlas_zaxpby) { catlas_zaxpby((int)A(c, 0), gp(A(c, 1)), gp(A(c, 2)), (int)A(c, 3), gp(A(c, 4)), gp(A(c, 5)), (int)A(c, 6)); }
BRIDGE(v_catlas_zset) { catlas_zset((int)A(c, 0), gp(A(c, 1)), gp(A(c, 2)), (int)A(c, 3)); }
BRIDGE(v_cblas_caxpy) { cblas_caxpy((int)A(c, 0), gp(A(c, 1)), gp(A(c, 2)), (int)A(c, 3), gp(A(c, 4)), (int)A(c, 5)); }
BRIDGE(v_cblas_ccopy) { cblas_ccopy((int)A(c, 0), gp(A(c, 1)), (int)A(c, 2), gp(A(c, 3)), (int)A(c, 4)); }
BRIDGE(v_cblas_cdotc_sub) { cblas_cdotc_sub((int)A(c, 0), gp(A(c, 1)), (int)A(c, 2), gp(A(c, 3)), (int)A(c, 4), gp(A(c, 5))); }
BRIDGE(v_cblas_cdotu_sub) { cblas_cdotu_sub((int)A(c, 0), gp(A(c, 1)), (int)A(c, 2), gp(A(c, 3)), (int)A(c, 4), gp(A(c, 5))); }
BRIDGE(v_cblas_cgbmv) { cblas_cgbmv((int)A(c, 0), (int)A(c, 1), (int)A(c, 2), (int)A(c, 3), (int)A(c, 4), (int)A(c, 5), gp(A(c, 6)), gp(A(c, 7)), (int)A(c, 8), gp(A(c, 9)), (int)A(c, 10), gp(A(c, 11)), gp(A(c, 12)), (int)A(c, 13)); }
BRIDGE(v_cblas_cgemm) { cblas_cgemm((int)A(c, 0), (int)A(c, 1), (int)A(c, 2), (int)A(c, 3), (int)A(c, 4), (int)A(c, 5), gp(A(c, 6)), gp(A(c, 7)), (int)A(c, 8), gp(A(c, 9)), (int)A(c, 10), gp(A(c, 11)), gp(A(c, 12)), (int)A(c, 13)); }
BRIDGE(v_cblas_cgemv) { cblas_cgemv((int)A(c, 0), (int)A(c, 1), (int)A(c, 2), (int)A(c, 3), gp(A(c, 4)), gp(A(c, 5)), (int)A(c, 6), gp(A(c, 7)), (int)A(c, 8), gp(A(c, 9)), gp(A(c, 10)), (int)A(c, 11)); }
BRIDGE(v_cblas_cgerc) { cblas_cgerc((int)A(c, 0), (int)A(c, 1), (int)A(c, 2), gp(A(c, 3)), gp(A(c, 4)), (int)A(c, 5), gp(A(c, 6)), (int)A(c, 7), gp(A(c, 8)), (int)A(c, 9)); }
BRIDGE(v_cblas_cgeru) { cblas_cgeru((int)A(c, 0), (int)A(c, 1), (int)A(c, 2), gp(A(c, 3)), gp(A(c, 4)), (int)A(c, 5), gp(A(c, 6)), (int)A(c, 7), gp(A(c, 8)), (int)A(c, 9)); }
BRIDGE(v_cblas_chbmv) { cblas_chbmv((int)A(c, 0), (int)A(c, 1), (int)A(c, 2), (int)A(c, 3), gp(A(c, 4)), gp(A(c, 5)), (int)A(c, 6), gp(A(c, 7)), (int)A(c, 8), gp(A(c, 9)), gp(A(c, 10)), (int)A(c, 11)); }
BRIDGE(v_cblas_chemm) { cblas_chemm((int)A(c, 0), (int)A(c, 1), (int)A(c, 2), (int)A(c, 3), (int)A(c, 4), gp(A(c, 5)), gp(A(c, 6)), (int)A(c, 7), gp(A(c, 8)), (int)A(c, 9), gp(A(c, 10)), gp(A(c, 11)), (int)A(c, 12)); }
BRIDGE(v_cblas_chemv) { cblas_chemv((int)A(c, 0), (int)A(c, 1), (int)A(c, 2), gp(A(c, 3)), gp(A(c, 4)), (int)A(c, 5), gp(A(c, 6)), (int)A(c, 7), gp(A(c, 8)), gp(A(c, 9)), (int)A(c, 10)); }
BRIDGE(v_cblas_cher) { cblas_cher((int)A(c, 0), (int)A(c, 1), (int)A(c, 2), AF(c, 3), gp(A(c, 4)), (int)A(c, 5), gp(A(c, 6)), (int)A(c, 7)); }
BRIDGE(v_cblas_cher2) { cblas_cher2((int)A(c, 0), (int)A(c, 1), (int)A(c, 2), gp(A(c, 3)), gp(A(c, 4)), (int)A(c, 5), gp(A(c, 6)), (int)A(c, 7), gp(A(c, 8)), (int)A(c, 9)); }
BRIDGE(v_cblas_cher2k) { cblas_cher2k((int)A(c, 0), (int)A(c, 1), (int)A(c, 2), (int)A(c, 3), (int)A(c, 4), gp(A(c, 5)), gp(A(c, 6)), (int)A(c, 7), gp(A(c, 8)), (int)A(c, 9), AF(c, 10), gp(A(c, 11)), (int)A(c, 12)); }
BRIDGE(v_cblas_cherk) { cblas_cherk((int)A(c, 0), (int)A(c, 1), (int)A(c, 2), (int)A(c, 3), (int)A(c, 4), AF(c, 5), gp(A(c, 6)), (int)A(c, 7), AF(c, 8), gp(A(c, 9)), (int)A(c, 10)); }
BRIDGE(v_cblas_chpmv) { cblas_chpmv((int)A(c, 0), (int)A(c, 1), (int)A(c, 2), gp(A(c, 3)), gp(A(c, 4)), gp(A(c, 5)), (int)A(c, 6), gp(A(c, 7)), gp(A(c, 8)), (int)A(c, 9)); }
BRIDGE(v_cblas_chpr) { cblas_chpr((int)A(c, 0), (int)A(c, 1), (int)A(c, 2), AF(c, 3), gp(A(c, 4)), (int)A(c, 5), gp(A(c, 6))); }
BRIDGE(v_cblas_chpr2) { cblas_chpr2((int)A(c, 0), (int)A(c, 1), (int)A(c, 2), gp(A(c, 3)), gp(A(c, 4)), (int)A(c, 5), gp(A(c, 6)), (int)A(c, 7), gp(A(c, 8))); }
BRIDGE(v_cblas_crotg) { cblas_crotg(gp(A(c, 0)), gp(A(c, 1)), gp(A(c, 2)), gp(A(c, 3))); }
BRIDGE(v_cblas_cscal) { cblas_cscal((int)A(c, 0), gp(A(c, 1)), gp(A(c, 2)), (int)A(c, 3)); }
BRIDGE(v_cblas_csrot) { cblas_csrot((int)A(c, 0), gp(A(c, 1)), (int)A(c, 2), gp(A(c, 3)), (int)A(c, 4), AF(c, 5), AF(c, 6)); }
BRIDGE(v_cblas_csscal) { cblas_csscal((int)A(c, 0), AF(c, 1), gp(A(c, 2)), (int)A(c, 3)); }
BRIDGE(v_cblas_cswap) { cblas_cswap((int)A(c, 0), gp(A(c, 1)), (int)A(c, 2), gp(A(c, 3)), (int)A(c, 4)); }
BRIDGE(v_cblas_csymm) { cblas_csymm((int)A(c, 0), (int)A(c, 1), (int)A(c, 2), (int)A(c, 3), (int)A(c, 4), gp(A(c, 5)), gp(A(c, 6)), (int)A(c, 7), gp(A(c, 8)), (int)A(c, 9), gp(A(c, 10)), gp(A(c, 11)), (int)A(c, 12)); }
BRIDGE(v_cblas_csyr2k) { cblas_csyr2k((int)A(c, 0), (int)A(c, 1), (int)A(c, 2), (int)A(c, 3), (int)A(c, 4), gp(A(c, 5)), gp(A(c, 6)), (int)A(c, 7), gp(A(c, 8)), (int)A(c, 9), gp(A(c, 10)), gp(A(c, 11)), (int)A(c, 12)); }
BRIDGE(v_cblas_csyrk) { cblas_csyrk((int)A(c, 0), (int)A(c, 1), (int)A(c, 2), (int)A(c, 3), (int)A(c, 4), gp(A(c, 5)), gp(A(c, 6)), (int)A(c, 7), gp(A(c, 8)), gp(A(c, 9)), (int)A(c, 10)); }
BRIDGE(v_cblas_ctbmv) { cblas_ctbmv((int)A(c, 0), (int)A(c, 1), (int)A(c, 2), (int)A(c, 3), (int)A(c, 4), (int)A(c, 5), gp(A(c, 6)), (int)A(c, 7), gp(A(c, 8)), (int)A(c, 9)); }
BRIDGE(v_cblas_ctbsv) { cblas_ctbsv((int)A(c, 0), (int)A(c, 1), (int)A(c, 2), (int)A(c, 3), (int)A(c, 4), (int)A(c, 5), gp(A(c, 6)), (int)A(c, 7), gp(A(c, 8)), (int)A(c, 9)); }
BRIDGE(v_cblas_ctpmv) { cblas_ctpmv((int)A(c, 0), (int)A(c, 1), (int)A(c, 2), (int)A(c, 3), (int)A(c, 4), gp(A(c, 5)), gp(A(c, 6)), (int)A(c, 7)); }
BRIDGE(v_cblas_ctpsv) { cblas_ctpsv((int)A(c, 0), (int)A(c, 1), (int)A(c, 2), (int)A(c, 3), (int)A(c, 4), gp(A(c, 5)), gp(A(c, 6)), (int)A(c, 7)); }
BRIDGE(v_cblas_ctrmm) { cblas_ctrmm((int)A(c, 0), (int)A(c, 1), (int)A(c, 2), (int)A(c, 3), (int)A(c, 4), (int)A(c, 5), (int)A(c, 6), gp(A(c, 7)), gp(A(c, 8)), (int)A(c, 9), gp(A(c, 10)), (int)A(c, 11)); }
BRIDGE(v_cblas_ctrmv) { cblas_ctrmv((int)A(c, 0), (int)A(c, 1), (int)A(c, 2), (int)A(c, 3), (int)A(c, 4), gp(A(c, 5)), (int)A(c, 6), gp(A(c, 7)), (int)A(c, 8)); }
BRIDGE(v_cblas_ctrsm) { cblas_ctrsm((int)A(c, 0), (int)A(c, 1), (int)A(c, 2), (int)A(c, 3), (int)A(c, 4), (int)A(c, 5), (int)A(c, 6), gp(A(c, 7)), gp(A(c, 8)), (int)A(c, 9), gp(A(c, 10)), (int)A(c, 11)); }
BRIDGE(v_cblas_ctrsv) { cblas_ctrsv((int)A(c, 0), (int)A(c, 1), (int)A(c, 2), (int)A(c, 3), (int)A(c, 4), gp(A(c, 5)), (int)A(c, 6), gp(A(c, 7)), (int)A(c, 8)); }
BRIDGE(v_cblas_dasum) { RD(c, cblas_dasum((int)A(c, 0), gp(A(c, 1)), (int)A(c, 2))); }
BRIDGE(v_cblas_daxpy) { cblas_daxpy((int)A(c, 0), AD(c, 1), gp(A(c, 3)), (int)A(c, 4), gp(A(c, 5)), (int)A(c, 6)); }
BRIDGE(v_cblas_dcopy) { cblas_dcopy((int)A(c, 0), gp(A(c, 1)), (int)A(c, 2), gp(A(c, 3)), (int)A(c, 4)); }
BRIDGE(v_cblas_ddot) { RD(c, cblas_ddot((int)A(c, 0), gp(A(c, 1)), (int)A(c, 2), gp(A(c, 3)), (int)A(c, 4))); }
BRIDGE(v_cblas_dgbmv) { cblas_dgbmv((int)A(c, 0), (int)A(c, 1), (int)A(c, 2), (int)A(c, 3), (int)A(c, 4), (int)A(c, 5), AD(c, 6), gp(A(c, 8)), (int)A(c, 9), gp(A(c, 10)), (int)A(c, 11), AD(c, 12), gp(A(c, 14)), (int)A(c, 15)); }
BRIDGE(v_cblas_dgemm) { cblas_dgemm((int)A(c, 0), (int)A(c, 1), (int)A(c, 2), (int)A(c, 3), (int)A(c, 4), (int)A(c, 5), AD(c, 6), gp(A(c, 8)), (int)A(c, 9), gp(A(c, 10)), (int)A(c, 11), AD(c, 12), gp(A(c, 14)), (int)A(c, 15)); }
BRIDGE(v_cblas_dgemv) { cblas_dgemv((int)A(c, 0), (int)A(c, 1), (int)A(c, 2), (int)A(c, 3), AD(c, 4), gp(A(c, 6)), (int)A(c, 7), gp(A(c, 8)), (int)A(c, 9), AD(c, 10), gp(A(c, 12)), (int)A(c, 13)); }
BRIDGE(v_cblas_dger) { cblas_dger((int)A(c, 0), (int)A(c, 1), (int)A(c, 2), AD(c, 3), gp(A(c, 5)), (int)A(c, 6), gp(A(c, 7)), (int)A(c, 8), gp(A(c, 9)), (int)A(c, 10)); }
BRIDGE(v_cblas_dnrm2) { RD(c, cblas_dnrm2((int)A(c, 0), gp(A(c, 1)), (int)A(c, 2))); }
BRIDGE(v_cblas_drot) { cblas_drot((int)A(c, 0), gp(A(c, 1)), (int)A(c, 2), gp(A(c, 3)), (int)A(c, 4), AD(c, 5), AD(c, 7)); }
BRIDGE(v_cblas_drotg) { cblas_drotg(gp(A(c, 0)), gp(A(c, 1)), gp(A(c, 2)), gp(A(c, 3))); }
BRIDGE(v_cblas_drotm) { cblas_drotm((int)A(c, 0), gp(A(c, 1)), (int)A(c, 2), gp(A(c, 3)), (int)A(c, 4), gp(A(c, 5))); }
BRIDGE(v_cblas_drotmg) { cblas_drotmg(gp(A(c, 0)), gp(A(c, 1)), gp(A(c, 2)), AD(c, 3), gp(A(c, 5))); }
BRIDGE(v_cblas_dsbmv) { cblas_dsbmv((int)A(c, 0), (int)A(c, 1), (int)A(c, 2), (int)A(c, 3), AD(c, 4), gp(A(c, 6)), (int)A(c, 7), gp(A(c, 8)), (int)A(c, 9), AD(c, 10), gp(A(c, 12)), (int)A(c, 13)); }
BRIDGE(v_cblas_dscal) { cblas_dscal((int)A(c, 0), AD(c, 1), gp(A(c, 3)), (int)A(c, 4)); }
BRIDGE(v_cblas_dsdot) { RD(c, cblas_dsdot((int)A(c, 0), gp(A(c, 1)), (int)A(c, 2), gp(A(c, 3)), (int)A(c, 4))); }
BRIDGE(v_cblas_dspmv) { cblas_dspmv((int)A(c, 0), (int)A(c, 1), (int)A(c, 2), AD(c, 3), gp(A(c, 5)), gp(A(c, 6)), (int)A(c, 7), AD(c, 8), gp(A(c, 10)), (int)A(c, 11)); }
BRIDGE(v_cblas_dspr) { cblas_dspr((int)A(c, 0), (int)A(c, 1), (int)A(c, 2), AD(c, 3), gp(A(c, 5)), (int)A(c, 6), gp(A(c, 7))); }
BRIDGE(v_cblas_dspr2) { cblas_dspr2((int)A(c, 0), (int)A(c, 1), (int)A(c, 2), AD(c, 3), gp(A(c, 5)), (int)A(c, 6), gp(A(c, 7)), (int)A(c, 8), gp(A(c, 9))); }
BRIDGE(v_cblas_dswap) { cblas_dswap((int)A(c, 0), gp(A(c, 1)), (int)A(c, 2), gp(A(c, 3)), (int)A(c, 4)); }
BRIDGE(v_cblas_dsymm) { cblas_dsymm((int)A(c, 0), (int)A(c, 1), (int)A(c, 2), (int)A(c, 3), (int)A(c, 4), AD(c, 5), gp(A(c, 7)), (int)A(c, 8), gp(A(c, 9)), (int)A(c, 10), AD(c, 11), gp(A(c, 13)), (int)A(c, 14)); }
BRIDGE(v_cblas_dsymv) { cblas_dsymv((int)A(c, 0), (int)A(c, 1), (int)A(c, 2), AD(c, 3), gp(A(c, 5)), (int)A(c, 6), gp(A(c, 7)), (int)A(c, 8), AD(c, 9), gp(A(c, 11)), (int)A(c, 12)); }
BRIDGE(v_cblas_dsyr) { cblas_dsyr((int)A(c, 0), (int)A(c, 1), (int)A(c, 2), AD(c, 3), gp(A(c, 5)), (int)A(c, 6), gp(A(c, 7)), (int)A(c, 8)); }
BRIDGE(v_cblas_dsyr2) { cblas_dsyr2((int)A(c, 0), (int)A(c, 1), (int)A(c, 2), AD(c, 3), gp(A(c, 5)), (int)A(c, 6), gp(A(c, 7)), (int)A(c, 8), gp(A(c, 9)), (int)A(c, 10)); }
BRIDGE(v_cblas_dsyr2k) { cblas_dsyr2k((int)A(c, 0), (int)A(c, 1), (int)A(c, 2), (int)A(c, 3), (int)A(c, 4), AD(c, 5), gp(A(c, 7)), (int)A(c, 8), gp(A(c, 9)), (int)A(c, 10), AD(c, 11), gp(A(c, 13)), (int)A(c, 14)); }
BRIDGE(v_cblas_dsyrk) { cblas_dsyrk((int)A(c, 0), (int)A(c, 1), (int)A(c, 2), (int)A(c, 3), (int)A(c, 4), AD(c, 5), gp(A(c, 7)), (int)A(c, 8), AD(c, 9), gp(A(c, 11)), (int)A(c, 12)); }
BRIDGE(v_cblas_dtbmv) { cblas_dtbmv((int)A(c, 0), (int)A(c, 1), (int)A(c, 2), (int)A(c, 3), (int)A(c, 4), (int)A(c, 5), gp(A(c, 6)), (int)A(c, 7), gp(A(c, 8)), (int)A(c, 9)); }
BRIDGE(v_cblas_dtbsv) { cblas_dtbsv((int)A(c, 0), (int)A(c, 1), (int)A(c, 2), (int)A(c, 3), (int)A(c, 4), (int)A(c, 5), gp(A(c, 6)), (int)A(c, 7), gp(A(c, 8)), (int)A(c, 9)); }
BRIDGE(v_cblas_dtpmv) { cblas_dtpmv((int)A(c, 0), (int)A(c, 1), (int)A(c, 2), (int)A(c, 3), (int)A(c, 4), gp(A(c, 5)), gp(A(c, 6)), (int)A(c, 7)); }
BRIDGE(v_cblas_dtpsv) { cblas_dtpsv((int)A(c, 0), (int)A(c, 1), (int)A(c, 2), (int)A(c, 3), (int)A(c, 4), gp(A(c, 5)), gp(A(c, 6)), (int)A(c, 7)); }
BRIDGE(v_cblas_dtrmm) { cblas_dtrmm((int)A(c, 0), (int)A(c, 1), (int)A(c, 2), (int)A(c, 3), (int)A(c, 4), (int)A(c, 5), (int)A(c, 6), AD(c, 7), gp(A(c, 9)), (int)A(c, 10), gp(A(c, 11)), (int)A(c, 12)); }
BRIDGE(v_cblas_dtrmv) { cblas_dtrmv((int)A(c, 0), (int)A(c, 1), (int)A(c, 2), (int)A(c, 3), (int)A(c, 4), gp(A(c, 5)), (int)A(c, 6), gp(A(c, 7)), (int)A(c, 8)); }
BRIDGE(v_cblas_dtrsm) { cblas_dtrsm((int)A(c, 0), (int)A(c, 1), (int)A(c, 2), (int)A(c, 3), (int)A(c, 4), (int)A(c, 5), (int)A(c, 6), AD(c, 7), gp(A(c, 9)), (int)A(c, 10), gp(A(c, 11)), (int)A(c, 12)); }
BRIDGE(v_cblas_dtrsv) { cblas_dtrsv((int)A(c, 0), (int)A(c, 1), (int)A(c, 2), (int)A(c, 3), (int)A(c, 4), gp(A(c, 5)), (int)A(c, 6), gp(A(c, 7)), (int)A(c, 8)); }
BRIDGE(v_cblas_dzasum) { RD(c, cblas_dzasum((int)A(c, 0), gp(A(c, 1)), (int)A(c, 2))); }
BRIDGE(v_cblas_dznrm2) { RD(c, cblas_dznrm2((int)A(c, 0), gp(A(c, 1)), (int)A(c, 2))); }
BRIDGE(v_cblas_icamax) { R32(c, (uint32_t)cblas_icamax((int)A(c, 0), gp(A(c, 1)), (int)A(c, 2))); }
BRIDGE(v_cblas_idamax) { R32(c, (uint32_t)cblas_idamax((int)A(c, 0), gp(A(c, 1)), (int)A(c, 2))); }
BRIDGE(v_cblas_isamax) { R32(c, (uint32_t)cblas_isamax((int)A(c, 0), gp(A(c, 1)), (int)A(c, 2))); }
BRIDGE(v_cblas_izamax) { R32(c, (uint32_t)cblas_izamax((int)A(c, 0), gp(A(c, 1)), (int)A(c, 2))); }
BRIDGE(v_cblas_sasum) { RD(c, cblas_sasum((int)A(c, 0), gp(A(c, 1)), (int)A(c, 2))); }
BRIDGE(v_cblas_saxpy) { cblas_saxpy((int)A(c, 0), AF(c, 1), gp(A(c, 2)), (int)A(c, 3), gp(A(c, 4)), (int)A(c, 5)); }
BRIDGE(v_cblas_scasum) { RD(c, cblas_scasum((int)A(c, 0), gp(A(c, 1)), (int)A(c, 2))); }
BRIDGE(v_cblas_scnrm2) { RD(c, cblas_scnrm2((int)A(c, 0), gp(A(c, 1)), (int)A(c, 2))); }
BRIDGE(v_cblas_scopy) { cblas_scopy((int)A(c, 0), gp(A(c, 1)), (int)A(c, 2), gp(A(c, 3)), (int)A(c, 4)); }
BRIDGE(v_cblas_sdot) { RD(c, cblas_sdot((int)A(c, 0), gp(A(c, 1)), (int)A(c, 2), gp(A(c, 3)), (int)A(c, 4))); }
BRIDGE(v_cblas_sdsdot) { RD(c, cblas_sdsdot((int)A(c, 0), AF(c, 1), gp(A(c, 2)), (int)A(c, 3), gp(A(c, 4)), (int)A(c, 5))); }
BRIDGE(v_cblas_sgbmv) { cblas_sgbmv((int)A(c, 0), (int)A(c, 1), (int)A(c, 2), (int)A(c, 3), (int)A(c, 4), (int)A(c, 5), AF(c, 6), gp(A(c, 7)), (int)A(c, 8), gp(A(c, 9)), (int)A(c, 10), AF(c, 11), gp(A(c, 12)), (int)A(c, 13)); }
BRIDGE(v_cblas_sgemm) { cblas_sgemm((int)A(c, 0), (int)A(c, 1), (int)A(c, 2), (int)A(c, 3), (int)A(c, 4), (int)A(c, 5), AF(c, 6), gp(A(c, 7)), (int)A(c, 8), gp(A(c, 9)), (int)A(c, 10), AF(c, 11), gp(A(c, 12)), (int)A(c, 13)); }
BRIDGE(v_cblas_sgemv) { cblas_sgemv((int)A(c, 0), (int)A(c, 1), (int)A(c, 2), (int)A(c, 3), AF(c, 4), gp(A(c, 5)), (int)A(c, 6), gp(A(c, 7)), (int)A(c, 8), AF(c, 9), gp(A(c, 10)), (int)A(c, 11)); }
BRIDGE(v_cblas_sger) { cblas_sger((int)A(c, 0), (int)A(c, 1), (int)A(c, 2), AF(c, 3), gp(A(c, 4)), (int)A(c, 5), gp(A(c, 6)), (int)A(c, 7), gp(A(c, 8)), (int)A(c, 9)); }
BRIDGE(v_cblas_snrm2) { RD(c, cblas_snrm2((int)A(c, 0), gp(A(c, 1)), (int)A(c, 2))); }
BRIDGE(v_cblas_srot) { cblas_srot((int)A(c, 0), gp(A(c, 1)), (int)A(c, 2), gp(A(c, 3)), (int)A(c, 4), AF(c, 5), AF(c, 6)); }
BRIDGE(v_cblas_srotg) { cblas_srotg(gp(A(c, 0)), gp(A(c, 1)), gp(A(c, 2)), gp(A(c, 3))); }
BRIDGE(v_cblas_srotm) { cblas_srotm((int)A(c, 0), gp(A(c, 1)), (int)A(c, 2), gp(A(c, 3)), (int)A(c, 4), gp(A(c, 5))); }
BRIDGE(v_cblas_srotmg) { cblas_srotmg(gp(A(c, 0)), gp(A(c, 1)), gp(A(c, 2)), AF(c, 3), gp(A(c, 4))); }
BRIDGE(v_cblas_ssbmv) { cblas_ssbmv((int)A(c, 0), (int)A(c, 1), (int)A(c, 2), (int)A(c, 3), AF(c, 4), gp(A(c, 5)), (int)A(c, 6), gp(A(c, 7)), (int)A(c, 8), AF(c, 9), gp(A(c, 10)), (int)A(c, 11)); }
BRIDGE(v_cblas_sscal) { cblas_sscal((int)A(c, 0), AF(c, 1), gp(A(c, 2)), (int)A(c, 3)); }
BRIDGE(v_cblas_sspmv) { cblas_sspmv((int)A(c, 0), (int)A(c, 1), (int)A(c, 2), AF(c, 3), gp(A(c, 4)), gp(A(c, 5)), (int)A(c, 6), AF(c, 7), gp(A(c, 8)), (int)A(c, 9)); }
BRIDGE(v_cblas_sspr) { cblas_sspr((int)A(c, 0), (int)A(c, 1), (int)A(c, 2), AF(c, 3), gp(A(c, 4)), (int)A(c, 5), gp(A(c, 6))); }
BRIDGE(v_cblas_sspr2) { cblas_sspr2((int)A(c, 0), (int)A(c, 1), (int)A(c, 2), AF(c, 3), gp(A(c, 4)), (int)A(c, 5), gp(A(c, 6)), (int)A(c, 7), gp(A(c, 8))); }
BRIDGE(v_cblas_sswap) { cblas_sswap((int)A(c, 0), gp(A(c, 1)), (int)A(c, 2), gp(A(c, 3)), (int)A(c, 4)); }
BRIDGE(v_cblas_ssymm) { cblas_ssymm((int)A(c, 0), (int)A(c, 1), (int)A(c, 2), (int)A(c, 3), (int)A(c, 4), AF(c, 5), gp(A(c, 6)), (int)A(c, 7), gp(A(c, 8)), (int)A(c, 9), AF(c, 10), gp(A(c, 11)), (int)A(c, 12)); }
BRIDGE(v_cblas_ssymv) { cblas_ssymv((int)A(c, 0), (int)A(c, 1), (int)A(c, 2), AF(c, 3), gp(A(c, 4)), (int)A(c, 5), gp(A(c, 6)), (int)A(c, 7), AF(c, 8), gp(A(c, 9)), (int)A(c, 10)); }
BRIDGE(v_cblas_ssyr) { cblas_ssyr((int)A(c, 0), (int)A(c, 1), (int)A(c, 2), AF(c, 3), gp(A(c, 4)), (int)A(c, 5), gp(A(c, 6)), (int)A(c, 7)); }
BRIDGE(v_cblas_ssyr2) { cblas_ssyr2((int)A(c, 0), (int)A(c, 1), (int)A(c, 2), AF(c, 3), gp(A(c, 4)), (int)A(c, 5), gp(A(c, 6)), (int)A(c, 7), gp(A(c, 8)), (int)A(c, 9)); }
BRIDGE(v_cblas_ssyr2k) { cblas_ssyr2k((int)A(c, 0), (int)A(c, 1), (int)A(c, 2), (int)A(c, 3), (int)A(c, 4), AF(c, 5), gp(A(c, 6)), (int)A(c, 7), gp(A(c, 8)), (int)A(c, 9), AF(c, 10), gp(A(c, 11)), (int)A(c, 12)); }
BRIDGE(v_cblas_ssyrk) { cblas_ssyrk((int)A(c, 0), (int)A(c, 1), (int)A(c, 2), (int)A(c, 3), (int)A(c, 4), AF(c, 5), gp(A(c, 6)), (int)A(c, 7), AF(c, 8), gp(A(c, 9)), (int)A(c, 10)); }
BRIDGE(v_cblas_stbmv) { cblas_stbmv((int)A(c, 0), (int)A(c, 1), (int)A(c, 2), (int)A(c, 3), (int)A(c, 4), (int)A(c, 5), gp(A(c, 6)), (int)A(c, 7), gp(A(c, 8)), (int)A(c, 9)); }
BRIDGE(v_cblas_stbsv) { cblas_stbsv((int)A(c, 0), (int)A(c, 1), (int)A(c, 2), (int)A(c, 3), (int)A(c, 4), (int)A(c, 5), gp(A(c, 6)), (int)A(c, 7), gp(A(c, 8)), (int)A(c, 9)); }
BRIDGE(v_cblas_stpmv) { cblas_stpmv((int)A(c, 0), (int)A(c, 1), (int)A(c, 2), (int)A(c, 3), (int)A(c, 4), gp(A(c, 5)), gp(A(c, 6)), (int)A(c, 7)); }
BRIDGE(v_cblas_stpsv) { cblas_stpsv((int)A(c, 0), (int)A(c, 1), (int)A(c, 2), (int)A(c, 3), (int)A(c, 4), gp(A(c, 5)), gp(A(c, 6)), (int)A(c, 7)); }
BRIDGE(v_cblas_strmm) { cblas_strmm((int)A(c, 0), (int)A(c, 1), (int)A(c, 2), (int)A(c, 3), (int)A(c, 4), (int)A(c, 5), (int)A(c, 6), AF(c, 7), gp(A(c, 8)), (int)A(c, 9), gp(A(c, 10)), (int)A(c, 11)); }
BRIDGE(v_cblas_strmv) { cblas_strmv((int)A(c, 0), (int)A(c, 1), (int)A(c, 2), (int)A(c, 3), (int)A(c, 4), gp(A(c, 5)), (int)A(c, 6), gp(A(c, 7)), (int)A(c, 8)); }
BRIDGE(v_cblas_strsm) { cblas_strsm((int)A(c, 0), (int)A(c, 1), (int)A(c, 2), (int)A(c, 3), (int)A(c, 4), (int)A(c, 5), (int)A(c, 6), AF(c, 7), gp(A(c, 8)), (int)A(c, 9), gp(A(c, 10)), (int)A(c, 11)); }
BRIDGE(v_cblas_strsv) { cblas_strsv((int)A(c, 0), (int)A(c, 1), (int)A(c, 2), (int)A(c, 3), (int)A(c, 4), gp(A(c, 5)), (int)A(c, 6), gp(A(c, 7)), (int)A(c, 8)); }
BRIDGE(v_cblas_zaxpy) { cblas_zaxpy((int)A(c, 0), gp(A(c, 1)), gp(A(c, 2)), (int)A(c, 3), gp(A(c, 4)), (int)A(c, 5)); }
BRIDGE(v_cblas_zcopy) { cblas_zcopy((int)A(c, 0), gp(A(c, 1)), (int)A(c, 2), gp(A(c, 3)), (int)A(c, 4)); }
BRIDGE(v_cblas_zdotc_sub) { cblas_zdotc_sub((int)A(c, 0), gp(A(c, 1)), (int)A(c, 2), gp(A(c, 3)), (int)A(c, 4), gp(A(c, 5))); }
BRIDGE(v_cblas_zdotu_sub) { cblas_zdotu_sub((int)A(c, 0), gp(A(c, 1)), (int)A(c, 2), gp(A(c, 3)), (int)A(c, 4), gp(A(c, 5))); }
BRIDGE(v_cblas_zdrot) { cblas_zdrot((int)A(c, 0), gp(A(c, 1)), (int)A(c, 2), gp(A(c, 3)), (int)A(c, 4), AD(c, 5), AD(c, 7)); }
BRIDGE(v_cblas_zdscal) { cblas_zdscal((int)A(c, 0), AD(c, 1), gp(A(c, 3)), (int)A(c, 4)); }
BRIDGE(v_cblas_zgbmv) { cblas_zgbmv((int)A(c, 0), (int)A(c, 1), (int)A(c, 2), (int)A(c, 3), (int)A(c, 4), (int)A(c, 5), gp(A(c, 6)), gp(A(c, 7)), (int)A(c, 8), gp(A(c, 9)), (int)A(c, 10), gp(A(c, 11)), gp(A(c, 12)), (int)A(c, 13)); }
BRIDGE(v_cblas_zgemm) { cblas_zgemm((int)A(c, 0), (int)A(c, 1), (int)A(c, 2), (int)A(c, 3), (int)A(c, 4), (int)A(c, 5), gp(A(c, 6)), gp(A(c, 7)), (int)A(c, 8), gp(A(c, 9)), (int)A(c, 10), gp(A(c, 11)), gp(A(c, 12)), (int)A(c, 13)); }
BRIDGE(v_cblas_zgemv) { cblas_zgemv((int)A(c, 0), (int)A(c, 1), (int)A(c, 2), (int)A(c, 3), gp(A(c, 4)), gp(A(c, 5)), (int)A(c, 6), gp(A(c, 7)), (int)A(c, 8), gp(A(c, 9)), gp(A(c, 10)), (int)A(c, 11)); }
BRIDGE(v_cblas_zgerc) { cblas_zgerc((int)A(c, 0), (int)A(c, 1), (int)A(c, 2), gp(A(c, 3)), gp(A(c, 4)), (int)A(c, 5), gp(A(c, 6)), (int)A(c, 7), gp(A(c, 8)), (int)A(c, 9)); }
BRIDGE(v_cblas_zgeru) { cblas_zgeru((int)A(c, 0), (int)A(c, 1), (int)A(c, 2), gp(A(c, 3)), gp(A(c, 4)), (int)A(c, 5), gp(A(c, 6)), (int)A(c, 7), gp(A(c, 8)), (int)A(c, 9)); }
BRIDGE(v_cblas_zhbmv) { cblas_zhbmv((int)A(c, 0), (int)A(c, 1), (int)A(c, 2), (int)A(c, 3), gp(A(c, 4)), gp(A(c, 5)), (int)A(c, 6), gp(A(c, 7)), (int)A(c, 8), gp(A(c, 9)), gp(A(c, 10)), (int)A(c, 11)); }
BRIDGE(v_cblas_zhemm) { cblas_zhemm((int)A(c, 0), (int)A(c, 1), (int)A(c, 2), (int)A(c, 3), (int)A(c, 4), gp(A(c, 5)), gp(A(c, 6)), (int)A(c, 7), gp(A(c, 8)), (int)A(c, 9), gp(A(c, 10)), gp(A(c, 11)), (int)A(c, 12)); }
BRIDGE(v_cblas_zhemv) { cblas_zhemv((int)A(c, 0), (int)A(c, 1), (int)A(c, 2), gp(A(c, 3)), gp(A(c, 4)), (int)A(c, 5), gp(A(c, 6)), (int)A(c, 7), gp(A(c, 8)), gp(A(c, 9)), (int)A(c, 10)); }
BRIDGE(v_cblas_zher) { cblas_zher((int)A(c, 0), (int)A(c, 1), (int)A(c, 2), AD(c, 3), gp(A(c, 5)), (int)A(c, 6), gp(A(c, 7)), (int)A(c, 8)); }
BRIDGE(v_cblas_zher2) { cblas_zher2((int)A(c, 0), (int)A(c, 1), (int)A(c, 2), gp(A(c, 3)), gp(A(c, 4)), (int)A(c, 5), gp(A(c, 6)), (int)A(c, 7), gp(A(c, 8)), (int)A(c, 9)); }
BRIDGE(v_cblas_zher2k) { cblas_zher2k((int)A(c, 0), (int)A(c, 1), (int)A(c, 2), (int)A(c, 3), (int)A(c, 4), gp(A(c, 5)), gp(A(c, 6)), (int)A(c, 7), gp(A(c, 8)), (int)A(c, 9), AD(c, 10), gp(A(c, 12)), (int)A(c, 13)); }
BRIDGE(v_cblas_zherk) { cblas_zherk((int)A(c, 0), (int)A(c, 1), (int)A(c, 2), (int)A(c, 3), (int)A(c, 4), AD(c, 5), gp(A(c, 7)), (int)A(c, 8), AD(c, 9), gp(A(c, 11)), (int)A(c, 12)); }
BRIDGE(v_cblas_zhpmv) { cblas_zhpmv((int)A(c, 0), (int)A(c, 1), (int)A(c, 2), gp(A(c, 3)), gp(A(c, 4)), gp(A(c, 5)), (int)A(c, 6), gp(A(c, 7)), gp(A(c, 8)), (int)A(c, 9)); }
BRIDGE(v_cblas_zhpr) { cblas_zhpr((int)A(c, 0), (int)A(c, 1), (int)A(c, 2), AD(c, 3), gp(A(c, 5)), (int)A(c, 6), gp(A(c, 7))); }
BRIDGE(v_cblas_zhpr2) { cblas_zhpr2((int)A(c, 0), (int)A(c, 1), (int)A(c, 2), gp(A(c, 3)), gp(A(c, 4)), (int)A(c, 5), gp(A(c, 6)), (int)A(c, 7), gp(A(c, 8))); }
BRIDGE(v_cblas_zrotg) { cblas_zrotg(gp(A(c, 0)), gp(A(c, 1)), gp(A(c, 2)), gp(A(c, 3))); }
BRIDGE(v_cblas_zscal) { cblas_zscal((int)A(c, 0), gp(A(c, 1)), gp(A(c, 2)), (int)A(c, 3)); }
BRIDGE(v_cblas_zswap) { cblas_zswap((int)A(c, 0), gp(A(c, 1)), (int)A(c, 2), gp(A(c, 3)), (int)A(c, 4)); }
BRIDGE(v_cblas_zsymm) { cblas_zsymm((int)A(c, 0), (int)A(c, 1), (int)A(c, 2), (int)A(c, 3), (int)A(c, 4), gp(A(c, 5)), gp(A(c, 6)), (int)A(c, 7), gp(A(c, 8)), (int)A(c, 9), gp(A(c, 10)), gp(A(c, 11)), (int)A(c, 12)); }
BRIDGE(v_cblas_zsyr2k) { cblas_zsyr2k((int)A(c, 0), (int)A(c, 1), (int)A(c, 2), (int)A(c, 3), (int)A(c, 4), gp(A(c, 5)), gp(A(c, 6)), (int)A(c, 7), gp(A(c, 8)), (int)A(c, 9), gp(A(c, 10)), gp(A(c, 11)), (int)A(c, 12)); }
BRIDGE(v_cblas_zsyrk) { cblas_zsyrk((int)A(c, 0), (int)A(c, 1), (int)A(c, 2), (int)A(c, 3), (int)A(c, 4), gp(A(c, 5)), gp(A(c, 6)), (int)A(c, 7), gp(A(c, 8)), gp(A(c, 9)), (int)A(c, 10)); }
BRIDGE(v_cblas_ztbmv) { cblas_ztbmv((int)A(c, 0), (int)A(c, 1), (int)A(c, 2), (int)A(c, 3), (int)A(c, 4), (int)A(c, 5), gp(A(c, 6)), (int)A(c, 7), gp(A(c, 8)), (int)A(c, 9)); }
BRIDGE(v_cblas_ztbsv) { cblas_ztbsv((int)A(c, 0), (int)A(c, 1), (int)A(c, 2), (int)A(c, 3), (int)A(c, 4), (int)A(c, 5), gp(A(c, 6)), (int)A(c, 7), gp(A(c, 8)), (int)A(c, 9)); }
BRIDGE(v_cblas_ztpmv) { cblas_ztpmv((int)A(c, 0), (int)A(c, 1), (int)A(c, 2), (int)A(c, 3), (int)A(c, 4), gp(A(c, 5)), gp(A(c, 6)), (int)A(c, 7)); }
BRIDGE(v_cblas_ztpsv) { cblas_ztpsv((int)A(c, 0), (int)A(c, 1), (int)A(c, 2), (int)A(c, 3), (int)A(c, 4), gp(A(c, 5)), gp(A(c, 6)), (int)A(c, 7)); }
BRIDGE(v_cblas_ztrmm) { cblas_ztrmm((int)A(c, 0), (int)A(c, 1), (int)A(c, 2), (int)A(c, 3), (int)A(c, 4), (int)A(c, 5), (int)A(c, 6), gp(A(c, 7)), gp(A(c, 8)), (int)A(c, 9), gp(A(c, 10)), (int)A(c, 11)); }
BRIDGE(v_cblas_ztrmv) { cblas_ztrmv((int)A(c, 0), (int)A(c, 1), (int)A(c, 2), (int)A(c, 3), (int)A(c, 4), gp(A(c, 5)), (int)A(c, 6), gp(A(c, 7)), (int)A(c, 8)); }
BRIDGE(v_cblas_ztrsm) { cblas_ztrsm((int)A(c, 0), (int)A(c, 1), (int)A(c, 2), (int)A(c, 3), (int)A(c, 4), (int)A(c, 5), (int)A(c, 6), gp(A(c, 7)), gp(A(c, 8)), (int)A(c, 9), gp(A(c, 10)), (int)A(c, 11)); }
BRIDGE(v_cblas_ztrsv) { cblas_ztrsv((int)A(c, 0), (int)A(c, 1), (int)A(c, 2), (int)A(c, 3), (int)A(c, 4), gp(A(c, 5)), (int)A(c, 6), gp(A(c, 7)), (int)A(c, 8)); }
BRIDGE(v_vDSP_blkman_window) { vDSP_blkman_window(gp(A(c, 0)), A(c, 1), (int)A(c, 2)); }
BRIDGE(v_vDSP_blkman_windowD) { vDSP_blkman_windowD(gp(A(c, 0)), A(c, 1), (int)A(c, 2)); }
BRIDGE(v_vDSP_conv) { vDSP_conv(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), stride(A(c, 3)), gp(A(c, 4)), stride(A(c, 5)), A(c, 6), A(c, 7)); }
BRIDGE(v_vDSP_convD) { vDSP_convD(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), stride(A(c, 3)), gp(A(c, 4)), stride(A(c, 5)), A(c, 6), A(c, 7)); }
BRIDGE(v_vDSP_ctoz) { DSPSplitComplex p2 = split(A(c, 2)); vDSP_ctoz(gp(A(c, 0)), stride(A(c, 1)), &p2, stride(A(c, 3)), A(c, 4)); }
BRIDGE(v_vDSP_ctozD) { DSPDoubleSplitComplex p2 = split_double(A(c, 2)); vDSP_ctozD(gp(A(c, 0)), stride(A(c, 1)), &p2, stride(A(c, 3)), A(c, 4)); }
BRIDGE(v_vDSP_deq22) { vDSP_deq22(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), gp(A(c, 3)), stride(A(c, 4)), A(c, 5)); }
BRIDGE(v_vDSP_deq22D) { vDSP_deq22D(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), gp(A(c, 3)), stride(A(c, 4)), A(c, 5)); }
BRIDGE(v_vDSP_desamp) { vDSP_desamp(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), gp(A(c, 3)), A(c, 4), A(c, 5)); }
BRIDGE(v_vDSP_desampD) { vDSP_desampD(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), gp(A(c, 3)), A(c, 4), A(c, 5)); }
BRIDGE(v_vDSP_dotpr) { vDSP_dotpr(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), stride(A(c, 3)), gp(A(c, 4)), A(c, 5)); }
BRIDGE(v_vDSP_dotprD) { vDSP_dotprD(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), stride(A(c, 3)), gp(A(c, 4)), A(c, 5)); }
BRIDGE(v_vDSP_f3x3) { vDSP_f3x3(gp(A(c, 0)), A(c, 1), A(c, 2), gp(A(c, 3)), gp(A(c, 4))); }
BRIDGE(v_vDSP_f3x3D) { vDSP_f3x3D(gp(A(c, 0)), A(c, 1), A(c, 2), gp(A(c, 3)), gp(A(c, 4))); }
BRIDGE(v_vDSP_f5x5) { vDSP_f5x5(gp(A(c, 0)), A(c, 1), A(c, 2), gp(A(c, 3)), gp(A(c, 4))); }
BRIDGE(v_vDSP_f5x5D) { vDSP_f5x5D(gp(A(c, 0)), A(c, 1), A(c, 2), gp(A(c, 3)), gp(A(c, 4))); }
BRIDGE(v_vDSP_fft2d_zip) { FFTSetup p0 = handle_host(A(c, 0)); if (!p0) return; DSPSplitComplex p1 = split(A(c, 1)); vDSP_fft2d_zip(p0, &p1, stride(A(c, 2)), stride(A(c, 3)), A(c, 4), A(c, 5), (int)A(c, 6)); }
BRIDGE(v_vDSP_fft2d_zipD) { FFTSetupD p0 = handle_host(A(c, 0)); if (!p0) return; DSPDoubleSplitComplex p1 = split_double(A(c, 1)); vDSP_fft2d_zipD(p0, &p1, stride(A(c, 2)), stride(A(c, 3)), A(c, 4), A(c, 5), (int)A(c, 6)); }
BRIDGE(v_vDSP_fft2d_zipt) { FFTSetup p0 = handle_host(A(c, 0)); if (!p0) return; DSPSplitComplex p1 = split(A(c, 1)); DSPSplitComplex p4 = split(A(c, 4)); vDSP_fft2d_zipt(p0, &p1, stride(A(c, 2)), stride(A(c, 3)), &p4, A(c, 5), A(c, 6), (int)A(c, 7)); }
BRIDGE(v_vDSP_fft2d_ziptD) { FFTSetupD p0 = handle_host(A(c, 0)); if (!p0) return; DSPDoubleSplitComplex p1 = split_double(A(c, 1)); DSPDoubleSplitComplex p4 = split_double(A(c, 4)); vDSP_fft2d_ziptD(p0, &p1, stride(A(c, 2)), stride(A(c, 3)), &p4, A(c, 5), A(c, 6), (int)A(c, 7)); }
BRIDGE(v_vDSP_fft2d_zop) { FFTSetup p0 = handle_host(A(c, 0)); if (!p0) return; DSPSplitComplex p1 = split(A(c, 1)); DSPSplitComplex p4 = split(A(c, 4)); vDSP_fft2d_zop(p0, &p1, stride(A(c, 2)), stride(A(c, 3)), &p4, stride(A(c, 5)), stride(A(c, 6)), A(c, 7), A(c, 8), (int)A(c, 9)); }
BRIDGE(v_vDSP_fft2d_zopD) { FFTSetupD p0 = handle_host(A(c, 0)); if (!p0) return; DSPDoubleSplitComplex p1 = split_double(A(c, 1)); DSPDoubleSplitComplex p4 = split_double(A(c, 4)); vDSP_fft2d_zopD(p0, &p1, stride(A(c, 2)), stride(A(c, 3)), &p4, stride(A(c, 5)), stride(A(c, 6)), A(c, 7), A(c, 8), (int)A(c, 9)); }
BRIDGE(v_vDSP_fft2d_zopt) { FFTSetup p0 = handle_host(A(c, 0)); if (!p0) return; DSPSplitComplex p1 = split(A(c, 1)); DSPSplitComplex p4 = split(A(c, 4)); DSPSplitComplex p7 = split(A(c, 7)); vDSP_fft2d_zopt(p0, &p1, stride(A(c, 2)), stride(A(c, 3)), &p4, stride(A(c, 5)), stride(A(c, 6)), &p7, A(c, 8), A(c, 9), (int)A(c, 10)); }
BRIDGE(v_vDSP_fft2d_zoptD) { FFTSetupD p0 = handle_host(A(c, 0)); if (!p0) return; DSPDoubleSplitComplex p1 = split_double(A(c, 1)); DSPDoubleSplitComplex p4 = split_double(A(c, 4)); DSPDoubleSplitComplex p7 = split_double(A(c, 7)); vDSP_fft2d_zoptD(p0, &p1, stride(A(c, 2)), stride(A(c, 3)), &p4, stride(A(c, 5)), stride(A(c, 6)), &p7, A(c, 8), A(c, 9), (int)A(c, 10)); }
BRIDGE(v_vDSP_fft2d_zrip) { FFTSetup p0 = handle_host(A(c, 0)); if (!p0) return; DSPSplitComplex p1 = split(A(c, 1)); vDSP_fft2d_zrip(p0, &p1, stride(A(c, 2)), stride(A(c, 3)), A(c, 4), A(c, 5), (int)A(c, 6)); }
BRIDGE(v_vDSP_fft2d_zripD) { FFTSetupD p0 = handle_host(A(c, 0)); if (!p0) return; DSPDoubleSplitComplex p1 = split_double(A(c, 1)); vDSP_fft2d_zripD(p0, &p1, stride(A(c, 2)), stride(A(c, 3)), A(c, 4), A(c, 5), (int)A(c, 6)); }
BRIDGE(v_vDSP_fft2d_zript) { FFTSetup p0 = handle_host(A(c, 0)); if (!p0) return; DSPSplitComplex p1 = split(A(c, 1)); DSPSplitComplex p4 = split(A(c, 4)); vDSP_fft2d_zript(p0, &p1, stride(A(c, 2)), stride(A(c, 3)), &p4, A(c, 5), A(c, 6), (int)A(c, 7)); }
BRIDGE(v_vDSP_fft2d_zriptD) { FFTSetupD p0 = handle_host(A(c, 0)); if (!p0) return; DSPDoubleSplitComplex p1 = split_double(A(c, 1)); DSPDoubleSplitComplex p4 = split_double(A(c, 4)); vDSP_fft2d_zriptD(p0, &p1, stride(A(c, 2)), stride(A(c, 3)), &p4, A(c, 5), A(c, 6), (int)A(c, 7)); }
BRIDGE(v_vDSP_fft2d_zrop) { FFTSetup p0 = handle_host(A(c, 0)); if (!p0) return; DSPSplitComplex p1 = split(A(c, 1)); DSPSplitComplex p4 = split(A(c, 4)); vDSP_fft2d_zrop(p0, &p1, stride(A(c, 2)), stride(A(c, 3)), &p4, stride(A(c, 5)), stride(A(c, 6)), A(c, 7), A(c, 8), (int)A(c, 9)); }
BRIDGE(v_vDSP_fft2d_zropD) { FFTSetupD p0 = handle_host(A(c, 0)); if (!p0) return; DSPDoubleSplitComplex p1 = split_double(A(c, 1)); DSPDoubleSplitComplex p4 = split_double(A(c, 4)); vDSP_fft2d_zropD(p0, &p1, stride(A(c, 2)), stride(A(c, 3)), &p4, stride(A(c, 5)), stride(A(c, 6)), A(c, 7), A(c, 8), (int)A(c, 9)); }
BRIDGE(v_vDSP_fft2d_zropt) { FFTSetup p0 = handle_host(A(c, 0)); if (!p0) return; DSPSplitComplex p1 = split(A(c, 1)); DSPSplitComplex p4 = split(A(c, 4)); DSPSplitComplex p7 = split(A(c, 7)); vDSP_fft2d_zropt(p0, &p1, stride(A(c, 2)), stride(A(c, 3)), &p4, stride(A(c, 5)), stride(A(c, 6)), &p7, A(c, 8), A(c, 9), (int)A(c, 10)); }
BRIDGE(v_vDSP_fft2d_zroptD) { FFTSetupD p0 = handle_host(A(c, 0)); if (!p0) return; DSPDoubleSplitComplex p1 = split_double(A(c, 1)); DSPDoubleSplitComplex p4 = split_double(A(c, 4)); DSPDoubleSplitComplex p7 = split_double(A(c, 7)); vDSP_fft2d_zroptD(p0, &p1, stride(A(c, 2)), stride(A(c, 3)), &p4, stride(A(c, 5)), stride(A(c, 6)), &p7, A(c, 8), A(c, 9), (int)A(c, 10)); }
BRIDGE(v_vDSP_fft3_zop) { FFTSetup p0 = handle_host(A(c, 0)); if (!p0) return; DSPSplitComplex p1 = split(A(c, 1)); DSPSplitComplex p3 = split(A(c, 3)); vDSP_fft3_zop(p0, &p1, stride(A(c, 2)), &p3, stride(A(c, 4)), A(c, 5), (int)A(c, 6)); }
BRIDGE(v_vDSP_fft3_zopD) { FFTSetupD p0 = handle_host(A(c, 0)); if (!p0) return; DSPDoubleSplitComplex p1 = split_double(A(c, 1)); DSPDoubleSplitComplex p3 = split_double(A(c, 3)); vDSP_fft3_zopD(p0, &p1, stride(A(c, 2)), &p3, stride(A(c, 4)), A(c, 5), (int)A(c, 6)); }
BRIDGE(v_vDSP_fft5_zop) { FFTSetup p0 = handle_host(A(c, 0)); if (!p0) return; DSPSplitComplex p1 = split(A(c, 1)); DSPSplitComplex p3 = split(A(c, 3)); vDSP_fft5_zop(p0, &p1, stride(A(c, 2)), &p3, stride(A(c, 4)), A(c, 5), (int)A(c, 6)); }
BRIDGE(v_vDSP_fft5_zopD) { FFTSetupD p0 = handle_host(A(c, 0)); if (!p0) return; DSPDoubleSplitComplex p1 = split_double(A(c, 1)); DSPDoubleSplitComplex p3 = split_double(A(c, 3)); vDSP_fft5_zopD(p0, &p1, stride(A(c, 2)), &p3, stride(A(c, 4)), A(c, 5), (int)A(c, 6)); }
BRIDGE(v_vDSP_fft_zip) { FFTSetup p0 = handle_host(A(c, 0)); if (!p0) return; DSPSplitComplex p1 = split(A(c, 1)); vDSP_fft_zip(p0, &p1, stride(A(c, 2)), A(c, 3), (int)A(c, 4)); }
BRIDGE(v_vDSP_fft_zipD) { FFTSetupD p0 = handle_host(A(c, 0)); if (!p0) return; DSPDoubleSplitComplex p1 = split_double(A(c, 1)); vDSP_fft_zipD(p0, &p1, stride(A(c, 2)), A(c, 3), (int)A(c, 4)); }
BRIDGE(v_vDSP_fft_zipt) { FFTSetup p0 = handle_host(A(c, 0)); if (!p0) return; DSPSplitComplex p1 = split(A(c, 1)); DSPSplitComplex p3 = split(A(c, 3)); vDSP_fft_zipt(p0, &p1, stride(A(c, 2)), &p3, A(c, 4), (int)A(c, 5)); }
BRIDGE(v_vDSP_fft_ziptD) { FFTSetupD p0 = handle_host(A(c, 0)); if (!p0) return; DSPDoubleSplitComplex p1 = split_double(A(c, 1)); DSPDoubleSplitComplex p3 = split_double(A(c, 3)); vDSP_fft_ziptD(p0, &p1, stride(A(c, 2)), &p3, A(c, 4), (int)A(c, 5)); }
BRIDGE(v_vDSP_fft_zop) { FFTSetup p0 = handle_host(A(c, 0)); if (!p0) return; DSPSplitComplex p1 = split(A(c, 1)); DSPSplitComplex p3 = split(A(c, 3)); vDSP_fft_zop(p0, &p1, stride(A(c, 2)), &p3, stride(A(c, 4)), A(c, 5), (int)A(c, 6)); }
BRIDGE(v_vDSP_fft_zopD) { FFTSetupD p0 = handle_host(A(c, 0)); if (!p0) return; DSPDoubleSplitComplex p1 = split_double(A(c, 1)); DSPDoubleSplitComplex p3 = split_double(A(c, 3)); vDSP_fft_zopD(p0, &p1, stride(A(c, 2)), &p3, stride(A(c, 4)), A(c, 5), (int)A(c, 6)); }
BRIDGE(v_vDSP_fft_zopt) { FFTSetup p0 = handle_host(A(c, 0)); if (!p0) return; DSPSplitComplex p1 = split(A(c, 1)); DSPSplitComplex p3 = split(A(c, 3)); DSPSplitComplex p5 = split(A(c, 5)); vDSP_fft_zopt(p0, &p1, stride(A(c, 2)), &p3, stride(A(c, 4)), &p5, A(c, 6), (int)A(c, 7)); }
BRIDGE(v_vDSP_fft_zoptD) { FFTSetupD p0 = handle_host(A(c, 0)); if (!p0) return; DSPDoubleSplitComplex p1 = split_double(A(c, 1)); DSPDoubleSplitComplex p3 = split_double(A(c, 3)); DSPDoubleSplitComplex p5 = split_double(A(c, 5)); vDSP_fft_zoptD(p0, &p1, stride(A(c, 2)), &p3, stride(A(c, 4)), &p5, A(c, 6), (int)A(c, 7)); }
BRIDGE(v_vDSP_fft_zrip) { FFTSetup p0 = handle_host(A(c, 0)); if (!p0) return; DSPSplitComplex p1 = split(A(c, 1)); vDSP_fft_zrip(p0, &p1, stride(A(c, 2)), A(c, 3), (int)A(c, 4)); }
BRIDGE(v_vDSP_fft_zripD) { FFTSetupD p0 = handle_host(A(c, 0)); if (!p0) return; DSPDoubleSplitComplex p1 = split_double(A(c, 1)); vDSP_fft_zripD(p0, &p1, stride(A(c, 2)), A(c, 3), (int)A(c, 4)); }
BRIDGE(v_vDSP_fft_zript) { FFTSetup p0 = handle_host(A(c, 0)); if (!p0) return; DSPSplitComplex p1 = split(A(c, 1)); DSPSplitComplex p3 = split(A(c, 3)); vDSP_fft_zript(p0, &p1, stride(A(c, 2)), &p3, A(c, 4), (int)A(c, 5)); }
BRIDGE(v_vDSP_fft_zriptD) { FFTSetupD p0 = handle_host(A(c, 0)); if (!p0) return; DSPDoubleSplitComplex p1 = split_double(A(c, 1)); DSPDoubleSplitComplex p3 = split_double(A(c, 3)); vDSP_fft_zriptD(p0, &p1, stride(A(c, 2)), &p3, A(c, 4), (int)A(c, 5)); }
BRIDGE(v_vDSP_fft_zrop) { FFTSetup p0 = handle_host(A(c, 0)); if (!p0) return; DSPSplitComplex p1 = split(A(c, 1)); DSPSplitComplex p3 = split(A(c, 3)); vDSP_fft_zrop(p0, &p1, stride(A(c, 2)), &p3, stride(A(c, 4)), A(c, 5), (int)A(c, 6)); }
BRIDGE(v_vDSP_fft_zropD) { FFTSetupD p0 = handle_host(A(c, 0)); if (!p0) return; DSPDoubleSplitComplex p1 = split_double(A(c, 1)); DSPDoubleSplitComplex p3 = split_double(A(c, 3)); vDSP_fft_zropD(p0, &p1, stride(A(c, 2)), &p3, stride(A(c, 4)), A(c, 5), (int)A(c, 6)); }
BRIDGE(v_vDSP_fft_zropt) { FFTSetup p0 = handle_host(A(c, 0)); if (!p0) return; DSPSplitComplex p1 = split(A(c, 1)); DSPSplitComplex p3 = split(A(c, 3)); DSPSplitComplex p5 = split(A(c, 5)); vDSP_fft_zropt(p0, &p1, stride(A(c, 2)), &p3, stride(A(c, 4)), &p5, A(c, 6), (int)A(c, 7)); }
BRIDGE(v_vDSP_fft_zroptD) { FFTSetupD p0 = handle_host(A(c, 0)); if (!p0) return; DSPDoubleSplitComplex p1 = split_double(A(c, 1)); DSPDoubleSplitComplex p3 = split_double(A(c, 3)); DSPDoubleSplitComplex p5 = split_double(A(c, 5)); vDSP_fft_zroptD(p0, &p1, stride(A(c, 2)), &p3, stride(A(c, 4)), &p5, A(c, 6), (int)A(c, 7)); }
BRIDGE(v_vDSP_fftm_zip) { FFTSetup p0 = handle_host(A(c, 0)); if (!p0) return; DSPSplitComplex p1 = split(A(c, 1)); vDSP_fftm_zip(p0, &p1, stride(A(c, 2)), stride(A(c, 3)), A(c, 4), A(c, 5), (int)A(c, 6)); }
BRIDGE(v_vDSP_fftm_zipD) { FFTSetupD p0 = handle_host(A(c, 0)); if (!p0) return; DSPDoubleSplitComplex p1 = split_double(A(c, 1)); vDSP_fftm_zipD(p0, &p1, stride(A(c, 2)), stride(A(c, 3)), A(c, 4), A(c, 5), (int)A(c, 6)); }
BRIDGE(v_vDSP_fftm_zipt) { FFTSetup p0 = handle_host(A(c, 0)); if (!p0) return; DSPSplitComplex p1 = split(A(c, 1)); DSPSplitComplex p4 = split(A(c, 4)); vDSP_fftm_zipt(p0, &p1, stride(A(c, 2)), stride(A(c, 3)), &p4, A(c, 5), A(c, 6), (int)A(c, 7)); }
BRIDGE(v_vDSP_fftm_ziptD) { FFTSetupD p0 = handle_host(A(c, 0)); if (!p0) return; DSPDoubleSplitComplex p1 = split_double(A(c, 1)); DSPDoubleSplitComplex p4 = split_double(A(c, 4)); vDSP_fftm_ziptD(p0, &p1, stride(A(c, 2)), stride(A(c, 3)), &p4, A(c, 5), A(c, 6), (int)A(c, 7)); }
BRIDGE(v_vDSP_fftm_zop) { FFTSetup p0 = handle_host(A(c, 0)); if (!p0) return; DSPSplitComplex p1 = split(A(c, 1)); DSPSplitComplex p4 = split(A(c, 4)); vDSP_fftm_zop(p0, &p1, stride(A(c, 2)), stride(A(c, 3)), &p4, stride(A(c, 5)), stride(A(c, 6)), A(c, 7), A(c, 8), (int)A(c, 9)); }
BRIDGE(v_vDSP_fftm_zopD) { FFTSetupD p0 = handle_host(A(c, 0)); if (!p0) return; DSPDoubleSplitComplex p1 = split_double(A(c, 1)); DSPDoubleSplitComplex p4 = split_double(A(c, 4)); vDSP_fftm_zopD(p0, &p1, stride(A(c, 2)), stride(A(c, 3)), &p4, stride(A(c, 5)), stride(A(c, 6)), A(c, 7), A(c, 8), (int)A(c, 9)); }
BRIDGE(v_vDSP_fftm_zopt) { FFTSetup p0 = handle_host(A(c, 0)); if (!p0) return; DSPSplitComplex p1 = split(A(c, 1)); DSPSplitComplex p4 = split(A(c, 4)); DSPSplitComplex p7 = split(A(c, 7)); vDSP_fftm_zopt(p0, &p1, stride(A(c, 2)), stride(A(c, 3)), &p4, stride(A(c, 5)), stride(A(c, 6)), &p7, A(c, 8), A(c, 9), (int)A(c, 10)); }
BRIDGE(v_vDSP_fftm_zoptD) { FFTSetupD p0 = handle_host(A(c, 0)); if (!p0) return; DSPDoubleSplitComplex p1 = split_double(A(c, 1)); DSPDoubleSplitComplex p4 = split_double(A(c, 4)); DSPDoubleSplitComplex p7 = split_double(A(c, 7)); vDSP_fftm_zoptD(p0, &p1, stride(A(c, 2)), stride(A(c, 3)), &p4, stride(A(c, 5)), stride(A(c, 6)), &p7, A(c, 8), A(c, 9), (int)A(c, 10)); }
BRIDGE(v_vDSP_fftm_zrip) { FFTSetup p0 = handle_host(A(c, 0)); if (!p0) return; DSPSplitComplex p1 = split(A(c, 1)); vDSP_fftm_zrip(p0, &p1, stride(A(c, 2)), stride(A(c, 3)), A(c, 4), A(c, 5), (int)A(c, 6)); }
BRIDGE(v_vDSP_fftm_zripD) { FFTSetupD p0 = handle_host(A(c, 0)); if (!p0) return; DSPDoubleSplitComplex p1 = split_double(A(c, 1)); vDSP_fftm_zripD(p0, &p1, stride(A(c, 2)), stride(A(c, 3)), A(c, 4), A(c, 5), (int)A(c, 6)); }
BRIDGE(v_vDSP_fftm_zript) { FFTSetup p0 = handle_host(A(c, 0)); if (!p0) return; DSPSplitComplex p1 = split(A(c, 1)); DSPSplitComplex p4 = split(A(c, 4)); vDSP_fftm_zript(p0, &p1, stride(A(c, 2)), stride(A(c, 3)), &p4, A(c, 5), A(c, 6), (int)A(c, 7)); }
BRIDGE(v_vDSP_fftm_zriptD) { FFTSetupD p0 = handle_host(A(c, 0)); if (!p0) return; DSPDoubleSplitComplex p1 = split_double(A(c, 1)); DSPDoubleSplitComplex p4 = split_double(A(c, 4)); vDSP_fftm_zriptD(p0, &p1, stride(A(c, 2)), stride(A(c, 3)), &p4, A(c, 5), A(c, 6), (int)A(c, 7)); }
BRIDGE(v_vDSP_fftm_zrop) { FFTSetup p0 = handle_host(A(c, 0)); if (!p0) return; DSPSplitComplex p1 = split(A(c, 1)); DSPSplitComplex p4 = split(A(c, 4)); vDSP_fftm_zrop(p0, &p1, stride(A(c, 2)), stride(A(c, 3)), &p4, stride(A(c, 5)), stride(A(c, 6)), A(c, 7), A(c, 8), (int)A(c, 9)); }
BRIDGE(v_vDSP_fftm_zropD) { FFTSetupD p0 = handle_host(A(c, 0)); if (!p0) return; DSPDoubleSplitComplex p1 = split_double(A(c, 1)); DSPDoubleSplitComplex p4 = split_double(A(c, 4)); vDSP_fftm_zropD(p0, &p1, stride(A(c, 2)), stride(A(c, 3)), &p4, stride(A(c, 5)), stride(A(c, 6)), A(c, 7), A(c, 8), (int)A(c, 9)); }
BRIDGE(v_vDSP_fftm_zropt) { FFTSetup p0 = handle_host(A(c, 0)); if (!p0) return; DSPSplitComplex p1 = split(A(c, 1)); DSPSplitComplex p4 = split(A(c, 4)); DSPSplitComplex p7 = split(A(c, 7)); vDSP_fftm_zropt(p0, &p1, stride(A(c, 2)), stride(A(c, 3)), &p4, stride(A(c, 5)), stride(A(c, 6)), &p7, A(c, 8), A(c, 9), (int)A(c, 10)); }
BRIDGE(v_vDSP_fftm_zroptD) { FFTSetupD p0 = handle_host(A(c, 0)); if (!p0) return; DSPDoubleSplitComplex p1 = split_double(A(c, 1)); DSPDoubleSplitComplex p4 = split_double(A(c, 4)); DSPDoubleSplitComplex p7 = split_double(A(c, 7)); vDSP_fftm_zroptD(p0, &p1, stride(A(c, 2)), stride(A(c, 3)), &p4, stride(A(c, 5)), stride(A(c, 6)), &p7, A(c, 8), A(c, 9), (int)A(c, 10)); }
BRIDGE(v_vDSP_hamm_window) { vDSP_hamm_window(gp(A(c, 0)), A(c, 1), (int)A(c, 2)); }
BRIDGE(v_vDSP_hamm_windowD) { vDSP_hamm_windowD(gp(A(c, 0)), A(c, 1), (int)A(c, 2)); }
BRIDGE(v_vDSP_hann_window) { vDSP_hann_window(gp(A(c, 0)), A(c, 1), (int)A(c, 2)); }
BRIDGE(v_vDSP_hann_windowD) { vDSP_hann_windowD(gp(A(c, 0)), A(c, 1), (int)A(c, 2)); }
BRIDGE(v_vDSP_imgfir) { vDSP_imgfir(gp(A(c, 0)), A(c, 1), A(c, 2), gp(A(c, 3)), gp(A(c, 4)), A(c, 5), A(c, 6)); }
BRIDGE(v_vDSP_imgfirD) { vDSP_imgfirD(gp(A(c, 0)), A(c, 1), A(c, 2), gp(A(c, 3)), gp(A(c, 4)), A(c, 5), A(c, 6)); }
BRIDGE(v_vDSP_maxmgv) { vDSP_maxmgv(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), A(c, 3)); }
BRIDGE(v_vDSP_maxmgvD) { vDSP_maxmgvD(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), A(c, 3)); }
BRIDGE(v_vDSP_maxmgvi) { vDSP_Length p3 = gr32(A(c, 3)); vDSP_maxmgvi(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), &p3, A(c, 4)); gw32(A(c, 3), (uint32_t)p3); }
BRIDGE(v_vDSP_maxmgviD) { vDSP_Length p3 = gr32(A(c, 3)); vDSP_maxmgviD(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), &p3, A(c, 4)); gw32(A(c, 3), (uint32_t)p3); }
BRIDGE(v_vDSP_maxv) { vDSP_maxv(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), A(c, 3)); }
BRIDGE(v_vDSP_maxvD) { vDSP_maxvD(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), A(c, 3)); }
BRIDGE(v_vDSP_maxvi) { vDSP_Length p3 = gr32(A(c, 3)); vDSP_maxvi(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), &p3, A(c, 4)); gw32(A(c, 3), (uint32_t)p3); }
BRIDGE(v_vDSP_maxviD) { vDSP_Length p3 = gr32(A(c, 3)); vDSP_maxviD(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), &p3, A(c, 4)); gw32(A(c, 3), (uint32_t)p3); }
BRIDGE(v_vDSP_meamgv) { vDSP_meamgv(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), A(c, 3)); }
BRIDGE(v_vDSP_meamgvD) { vDSP_meamgvD(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), A(c, 3)); }
BRIDGE(v_vDSP_meanv) { vDSP_meanv(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), A(c, 3)); }
BRIDGE(v_vDSP_meanvD) { vDSP_meanvD(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), A(c, 3)); }
BRIDGE(v_vDSP_measqv) { vDSP_measqv(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), A(c, 3)); }
BRIDGE(v_vDSP_measqvD) { vDSP_measqvD(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), A(c, 3)); }
BRIDGE(v_vDSP_minmgv) { vDSP_minmgv(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), A(c, 3)); }
BRIDGE(v_vDSP_minmgvD) { vDSP_minmgvD(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), A(c, 3)); }
BRIDGE(v_vDSP_minmgvi) { vDSP_Length p3 = gr32(A(c, 3)); vDSP_minmgvi(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), &p3, A(c, 4)); gw32(A(c, 3), (uint32_t)p3); }
BRIDGE(v_vDSP_minmgviD) { vDSP_Length p3 = gr32(A(c, 3)); vDSP_minmgviD(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), &p3, A(c, 4)); gw32(A(c, 3), (uint32_t)p3); }
BRIDGE(v_vDSP_minv) { vDSP_minv(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), A(c, 3)); }
BRIDGE(v_vDSP_minvD) { vDSP_minvD(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), A(c, 3)); }
BRIDGE(v_vDSP_minvi) { vDSP_Length p3 = gr32(A(c, 3)); vDSP_minvi(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), &p3, A(c, 4)); gw32(A(c, 3), (uint32_t)p3); }
BRIDGE(v_vDSP_minviD) { vDSP_Length p3 = gr32(A(c, 3)); vDSP_minviD(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), &p3, A(c, 4)); gw32(A(c, 3), (uint32_t)p3); }
BRIDGE(v_vDSP_mmov) { vDSP_mmov(gp(A(c, 0)), gp(A(c, 1)), A(c, 2), A(c, 3), A(c, 4), A(c, 5)); }
BRIDGE(v_vDSP_mmovD) { vDSP_mmovD(gp(A(c, 0)), gp(A(c, 1)), A(c, 2), A(c, 3), A(c, 4), A(c, 5)); }
BRIDGE(v_vDSP_mmul) { vDSP_mmul(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), stride(A(c, 3)), gp(A(c, 4)), stride(A(c, 5)), A(c, 6), A(c, 7), A(c, 8)); }
BRIDGE(v_vDSP_mmulD) { vDSP_mmulD(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), stride(A(c, 3)), gp(A(c, 4)), stride(A(c, 5)), A(c, 6), A(c, 7), A(c, 8)); }
BRIDGE(v_vDSP_mtrans) { vDSP_mtrans(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), stride(A(c, 3)), A(c, 4), A(c, 5)); }
BRIDGE(v_vDSP_mtransD) { vDSP_mtransD(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), stride(A(c, 3)), A(c, 4), A(c, 5)); }
BRIDGE(v_vDSP_mvessq) { vDSP_mvessq(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), A(c, 3)); }
BRIDGE(v_vDSP_mvessqD) { vDSP_mvessqD(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), A(c, 3)); }
BRIDGE(v_vDSP_nzcros) { vDSP_Length p3 = gr32(A(c, 3)); vDSP_Length p4 = gr32(A(c, 4)); vDSP_nzcros(gp(A(c, 0)), stride(A(c, 1)), A(c, 2), &p3, &p4, A(c, 5)); gw32(A(c, 3), (uint32_t)p3); gw32(A(c, 4), (uint32_t)p4); }
BRIDGE(v_vDSP_nzcrosD) { vDSP_Length p3 = gr32(A(c, 3)); vDSP_Length p4 = gr32(A(c, 4)); vDSP_nzcrosD(gp(A(c, 0)), stride(A(c, 1)), A(c, 2), &p3, &p4, A(c, 5)); gw32(A(c, 3), (uint32_t)p3); gw32(A(c, 4), (uint32_t)p4); }
BRIDGE(v_vDSP_polar) { vDSP_polar(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), stride(A(c, 3)), A(c, 4)); }
BRIDGE(v_vDSP_polarD) { vDSP_polarD(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), stride(A(c, 3)), A(c, 4)); }
BRIDGE(v_vDSP_rect) { vDSP_rect(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), stride(A(c, 3)), A(c, 4)); }
BRIDGE(v_vDSP_rectD) { vDSP_rectD(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), stride(A(c, 3)), A(c, 4)); }
BRIDGE(v_vDSP_rmsqv) { vDSP_rmsqv(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), A(c, 3)); }
BRIDGE(v_vDSP_rmsqvD) { vDSP_rmsqvD(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), A(c, 3)); }
BRIDGE(v_vDSP_svdiv) { vDSP_svdiv(gp(A(c, 0)), gp(A(c, 1)), stride(A(c, 2)), gp(A(c, 3)), stride(A(c, 4)), A(c, 5)); }
BRIDGE(v_vDSP_svdivD) { vDSP_svdivD(gp(A(c, 0)), gp(A(c, 1)), stride(A(c, 2)), gp(A(c, 3)), stride(A(c, 4)), A(c, 5)); }
BRIDGE(v_vDSP_sve) { vDSP_sve(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), A(c, 3)); }
BRIDGE(v_vDSP_sveD) { vDSP_sveD(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), A(c, 3)); }
BRIDGE(v_vDSP_svemg) { vDSP_svemg(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), A(c, 3)); }
BRIDGE(v_vDSP_svemgD) { vDSP_svemgD(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), A(c, 3)); }
BRIDGE(v_vDSP_svesq) { vDSP_svesq(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), A(c, 3)); }
BRIDGE(v_vDSP_svesqD) { vDSP_svesqD(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), A(c, 3)); }
BRIDGE(v_vDSP_svs) { vDSP_svs(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), A(c, 3)); }
BRIDGE(v_vDSP_svsD) { vDSP_svsD(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), A(c, 3)); }
BRIDGE(v_vDSP_vaam) { vDSP_vaam(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), stride(A(c, 3)), gp(A(c, 4)), stride(A(c, 5)), gp(A(c, 6)), stride(A(c, 7)), gp(A(c, 8)), stride(A(c, 9)), A(c, 10)); }
BRIDGE(v_vDSP_vaamD) { vDSP_vaamD(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), stride(A(c, 3)), gp(A(c, 4)), stride(A(c, 5)), gp(A(c, 6)), stride(A(c, 7)), gp(A(c, 8)), stride(A(c, 9)), A(c, 10)); }
BRIDGE(v_vDSP_vabs) { vDSP_vabs(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), stride(A(c, 3)), A(c, 4)); }
BRIDGE(v_vDSP_vabsD) { vDSP_vabsD(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), stride(A(c, 3)), A(c, 4)); }
BRIDGE(v_vDSP_vabsi) { vDSP_vabsi(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), stride(A(c, 3)), A(c, 4)); }
BRIDGE(v_vDSP_vadd) { vDSP_vadd(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), stride(A(c, 3)), gp(A(c, 4)), stride(A(c, 5)), A(c, 6)); }
BRIDGE(v_vDSP_vaddD) { vDSP_vaddD(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), stride(A(c, 3)), gp(A(c, 4)), stride(A(c, 5)), A(c, 6)); }
BRIDGE(v_vDSP_vam) { vDSP_vam(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), stride(A(c, 3)), gp(A(c, 4)), stride(A(c, 5)), gp(A(c, 6)), stride(A(c, 7)), A(c, 8)); }
BRIDGE(v_vDSP_vamD) { vDSP_vamD(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), stride(A(c, 3)), gp(A(c, 4)), stride(A(c, 5)), gp(A(c, 6)), stride(A(c, 7)), A(c, 8)); }
BRIDGE(v_vDSP_vasbm) { vDSP_vasbm(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), stride(A(c, 3)), gp(A(c, 4)), stride(A(c, 5)), gp(A(c, 6)), stride(A(c, 7)), gp(A(c, 8)), stride(A(c, 9)), A(c, 10)); }
BRIDGE(v_vDSP_vasbmD) { vDSP_vasbmD(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), stride(A(c, 3)), gp(A(c, 4)), stride(A(c, 5)), gp(A(c, 6)), stride(A(c, 7)), gp(A(c, 8)), stride(A(c, 9)), A(c, 10)); }
BRIDGE(v_vDSP_vasm) { vDSP_vasm(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), stride(A(c, 3)), gp(A(c, 4)), gp(A(c, 5)), stride(A(c, 6)), A(c, 7)); }
BRIDGE(v_vDSP_vasmD) { vDSP_vasmD(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), stride(A(c, 3)), gp(A(c, 4)), gp(A(c, 5)), stride(A(c, 6)), A(c, 7)); }
BRIDGE(v_vDSP_vavlin) { vDSP_vavlin(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), gp(A(c, 3)), stride(A(c, 4)), A(c, 5)); }
BRIDGE(v_vDSP_vavlinD) { vDSP_vavlinD(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), gp(A(c, 3)), stride(A(c, 4)), A(c, 5)); }
BRIDGE(v_vDSP_vclip) { vDSP_vclip(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), gp(A(c, 3)), gp(A(c, 4)), stride(A(c, 5)), A(c, 6)); }
BRIDGE(v_vDSP_vclipD) { vDSP_vclipD(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), gp(A(c, 3)), gp(A(c, 4)), stride(A(c, 5)), A(c, 6)); }
BRIDGE(v_vDSP_vclipc) { vDSP_Length p7 = gr32(A(c, 7)); vDSP_Length p8 = gr32(A(c, 8)); vDSP_vclipc(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), gp(A(c, 3)), gp(A(c, 4)), stride(A(c, 5)), A(c, 6), &p7, &p8); gw32(A(c, 7), (uint32_t)p7); gw32(A(c, 8), (uint32_t)p8); }
BRIDGE(v_vDSP_vclipcD) { vDSP_Length p7 = gr32(A(c, 7)); vDSP_Length p8 = gr32(A(c, 8)); vDSP_vclipcD(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), gp(A(c, 3)), gp(A(c, 4)), stride(A(c, 5)), A(c, 6), &p7, &p8); gw32(A(c, 7), (uint32_t)p7); gw32(A(c, 8), (uint32_t)p8); }
BRIDGE(v_vDSP_vclr) { vDSP_vclr(gp(A(c, 0)), stride(A(c, 1)), A(c, 2)); }
BRIDGE(v_vDSP_vclrD) { vDSP_vclrD(gp(A(c, 0)), stride(A(c, 1)), A(c, 2)); }
BRIDGE(v_vDSP_vcmprs) { vDSP_vcmprs(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), stride(A(c, 3)), gp(A(c, 4)), stride(A(c, 5)), A(c, 6)); }
BRIDGE(v_vDSP_vcmprsD) { vDSP_vcmprsD(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), stride(A(c, 3)), gp(A(c, 4)), stride(A(c, 5)), A(c, 6)); }
BRIDGE(v_vDSP_vdbcon) { vDSP_vdbcon(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), gp(A(c, 3)), stride(A(c, 4)), A(c, 5), A(c, 6)); }
BRIDGE(v_vDSP_vdbconD) { vDSP_vdbconD(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), gp(A(c, 3)), stride(A(c, 4)), A(c, 5), A(c, 6)); }
BRIDGE(v_vDSP_vdist) { vDSP_vdist(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), stride(A(c, 3)), gp(A(c, 4)), stride(A(c, 5)), A(c, 6)); }
BRIDGE(v_vDSP_vdistD) { vDSP_vdistD(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), stride(A(c, 3)), gp(A(c, 4)), stride(A(c, 5)), A(c, 6)); }
BRIDGE(v_vDSP_vdiv) { vDSP_vdiv(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), stride(A(c, 3)), gp(A(c, 4)), stride(A(c, 5)), A(c, 6)); }
BRIDGE(v_vDSP_vdivD) { vDSP_vdivD(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), stride(A(c, 3)), gp(A(c, 4)), stride(A(c, 5)), A(c, 6)); }
BRIDGE(v_vDSP_vdivi) { vDSP_vdivi(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), stride(A(c, 3)), gp(A(c, 4)), stride(A(c, 5)), A(c, 6)); }
BRIDGE(v_vDSP_vdpsp) { vDSP_vdpsp(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), stride(A(c, 3)), A(c, 4)); }
BRIDGE(v_vDSP_venvlp) { vDSP_venvlp(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), stride(A(c, 3)), gp(A(c, 4)), stride(A(c, 5)), gp(A(c, 6)), stride(A(c, 7)), A(c, 8)); }
BRIDGE(v_vDSP_venvlpD) { vDSP_venvlpD(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), stride(A(c, 3)), gp(A(c, 4)), stride(A(c, 5)), gp(A(c, 6)), stride(A(c, 7)), A(c, 8)); }
BRIDGE(v_vDSP_veqvi) { vDSP_veqvi(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), stride(A(c, 3)), gp(A(c, 4)), stride(A(c, 5)), A(c, 6)); }
BRIDGE(v_vDSP_vfill) { vDSP_vfill(gp(A(c, 0)), gp(A(c, 1)), stride(A(c, 2)), A(c, 3)); }
BRIDGE(v_vDSP_vfillD) { vDSP_vfillD(gp(A(c, 0)), gp(A(c, 1)), stride(A(c, 2)), A(c, 3)); }
BRIDGE(v_vDSP_vfilli) { vDSP_vfilli(gp(A(c, 0)), gp(A(c, 1)), stride(A(c, 2)), A(c, 3)); }
BRIDGE(v_vDSP_vfix16) { vDSP_vfix16(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), stride(A(c, 3)), A(c, 4)); }
BRIDGE(v_vDSP_vfix16D) { vDSP_vfix16D(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), stride(A(c, 3)), A(c, 4)); }
BRIDGE(v_vDSP_vfix32) { vDSP_vfix32(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), stride(A(c, 3)), A(c, 4)); }
BRIDGE(v_vDSP_vfix32D) { vDSP_vfix32D(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), stride(A(c, 3)), A(c, 4)); }
BRIDGE(v_vDSP_vfix8) { vDSP_vfix8(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), stride(A(c, 3)), A(c, 4)); }
BRIDGE(v_vDSP_vfix8D) { vDSP_vfix8D(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), stride(A(c, 3)), A(c, 4)); }
BRIDGE(v_vDSP_vfixr16) { vDSP_vfixr16(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), stride(A(c, 3)), A(c, 4)); }
BRIDGE(v_vDSP_vfixr16D) { vDSP_vfixr16D(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), stride(A(c, 3)), A(c, 4)); }
BRIDGE(v_vDSP_vfixr32) { vDSP_vfixr32(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), stride(A(c, 3)), A(c, 4)); }
BRIDGE(v_vDSP_vfixr32D) { vDSP_vfixr32D(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), stride(A(c, 3)), A(c, 4)); }
BRIDGE(v_vDSP_vfixr8) { vDSP_vfixr8(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), stride(A(c, 3)), A(c, 4)); }
BRIDGE(v_vDSP_vfixr8D) { vDSP_vfixr8D(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), stride(A(c, 3)), A(c, 4)); }
BRIDGE(v_vDSP_vfixru16) { vDSP_vfixru16(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), stride(A(c, 3)), A(c, 4)); }
BRIDGE(v_vDSP_vfixru16D) { vDSP_vfixru16D(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), stride(A(c, 3)), A(c, 4)); }
BRIDGE(v_vDSP_vfixru32) { vDSP_vfixru32(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), stride(A(c, 3)), A(c, 4)); }
BRIDGE(v_vDSP_vfixru32D) { vDSP_vfixru32D(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), stride(A(c, 3)), A(c, 4)); }
BRIDGE(v_vDSP_vfixru8) { vDSP_vfixru8(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), stride(A(c, 3)), A(c, 4)); }
BRIDGE(v_vDSP_vfixru8D) { vDSP_vfixru8D(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), stride(A(c, 3)), A(c, 4)); }
BRIDGE(v_vDSP_vfixu16) { vDSP_vfixu16(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), stride(A(c, 3)), A(c, 4)); }
BRIDGE(v_vDSP_vfixu16D) { vDSP_vfixu16D(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), stride(A(c, 3)), A(c, 4)); }
BRIDGE(v_vDSP_vfixu32) { vDSP_vfixu32(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), stride(A(c, 3)), A(c, 4)); }
BRIDGE(v_vDSP_vfixu32D) { vDSP_vfixu32D(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), stride(A(c, 3)), A(c, 4)); }
BRIDGE(v_vDSP_vfixu8) { vDSP_vfixu8(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), stride(A(c, 3)), A(c, 4)); }
BRIDGE(v_vDSP_vfixu8D) { vDSP_vfixu8D(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), stride(A(c, 3)), A(c, 4)); }
BRIDGE(v_vDSP_vflt16) { vDSP_vflt16(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), stride(A(c, 3)), A(c, 4)); }
BRIDGE(v_vDSP_vflt16D) { vDSP_vflt16D(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), stride(A(c, 3)), A(c, 4)); }
BRIDGE(v_vDSP_vflt32) { vDSP_vflt32(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), stride(A(c, 3)), A(c, 4)); }
BRIDGE(v_vDSP_vflt32D) { vDSP_vflt32D(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), stride(A(c, 3)), A(c, 4)); }
BRIDGE(v_vDSP_vflt8) { vDSP_vflt8(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), stride(A(c, 3)), A(c, 4)); }
BRIDGE(v_vDSP_vflt8D) { vDSP_vflt8D(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), stride(A(c, 3)), A(c, 4)); }
BRIDGE(v_vDSP_vfltu16) { vDSP_vfltu16(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), stride(A(c, 3)), A(c, 4)); }
BRIDGE(v_vDSP_vfltu16D) { vDSP_vfltu16D(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), stride(A(c, 3)), A(c, 4)); }
BRIDGE(v_vDSP_vfltu32) { vDSP_vfltu32(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), stride(A(c, 3)), A(c, 4)); }
BRIDGE(v_vDSP_vfltu32D) { vDSP_vfltu32D(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), stride(A(c, 3)), A(c, 4)); }
BRIDGE(v_vDSP_vfltu8) { vDSP_vfltu8(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), stride(A(c, 3)), A(c, 4)); }
BRIDGE(v_vDSP_vfltu8D) { vDSP_vfltu8D(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), stride(A(c, 3)), A(c, 4)); }
BRIDGE(v_vDSP_vfrac) { vDSP_vfrac(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), stride(A(c, 3)), A(c, 4)); }
BRIDGE(v_vDSP_vfracD) { vDSP_vfracD(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), stride(A(c, 3)), A(c, 4)); }
BRIDGE(v_vDSP_vgathr) { vDSP_Length p1 = gr32(A(c, 1)); vDSP_vgathr(gp(A(c, 0)), &p1, stride(A(c, 2)), gp(A(c, 3)), stride(A(c, 4)), A(c, 5)); gw32(A(c, 1), (uint32_t)p1); }
BRIDGE(v_vDSP_vgathrD) { vDSP_Length p1 = gr32(A(c, 1)); vDSP_vgathrD(gp(A(c, 0)), &p1, stride(A(c, 2)), gp(A(c, 3)), stride(A(c, 4)), A(c, 5)); gw32(A(c, 1), (uint32_t)p1); }
BRIDGE(v_vDSP_vgen) { vDSP_vgen(gp(A(c, 0)), gp(A(c, 1)), gp(A(c, 2)), stride(A(c, 3)), A(c, 4)); }
BRIDGE(v_vDSP_vgenD) { vDSP_vgenD(gp(A(c, 0)), gp(A(c, 1)), gp(A(c, 2)), stride(A(c, 3)), A(c, 4)); }
BRIDGE(v_vDSP_vgenp) { vDSP_vgenp(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), stride(A(c, 3)), gp(A(c, 4)), stride(A(c, 5)), A(c, 6), A(c, 7)); }
BRIDGE(v_vDSP_vgenpD) { vDSP_vgenpD(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), stride(A(c, 3)), gp(A(c, 4)), stride(A(c, 5)), A(c, 6), A(c, 7)); }
BRIDGE(v_vDSP_viclip) { vDSP_viclip(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), gp(A(c, 3)), gp(A(c, 4)), stride(A(c, 5)), A(c, 6)); }
BRIDGE(v_vDSP_viclipD) { vDSP_viclipD(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), gp(A(c, 3)), gp(A(c, 4)), stride(A(c, 5)), A(c, 6)); }
BRIDGE(v_vDSP_vindex) { vDSP_vindex(gp(A(c, 0)), gp(A(c, 1)), stride(A(c, 2)), gp(A(c, 3)), stride(A(c, 4)), A(c, 5)); }
BRIDGE(v_vDSP_vindexD) { vDSP_vindexD(gp(A(c, 0)), gp(A(c, 1)), stride(A(c, 2)), gp(A(c, 3)), stride(A(c, 4)), A(c, 5)); }
BRIDGE(v_vDSP_vintb) { vDSP_vintb(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), stride(A(c, 3)), gp(A(c, 4)), gp(A(c, 5)), stride(A(c, 6)), A(c, 7)); }
BRIDGE(v_vDSP_vintbD) { vDSP_vintbD(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), stride(A(c, 3)), gp(A(c, 4)), gp(A(c, 5)), stride(A(c, 6)), A(c, 7)); }
BRIDGE(v_vDSP_vlim) { vDSP_vlim(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), gp(A(c, 3)), gp(A(c, 4)), stride(A(c, 5)), A(c, 6)); }
BRIDGE(v_vDSP_vlimD) { vDSP_vlimD(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), gp(A(c, 3)), gp(A(c, 4)), stride(A(c, 5)), A(c, 6)); }
BRIDGE(v_vDSP_vlint) { vDSP_vlint(gp(A(c, 0)), gp(A(c, 1)), stride(A(c, 2)), gp(A(c, 3)), stride(A(c, 4)), A(c, 5), A(c, 6)); }
BRIDGE(v_vDSP_vlintD) { vDSP_vlintD(gp(A(c, 0)), gp(A(c, 1)), stride(A(c, 2)), gp(A(c, 3)), stride(A(c, 4)), A(c, 5), A(c, 6)); }
BRIDGE(v_vDSP_vma) { vDSP_vma(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), stride(A(c, 3)), gp(A(c, 4)), stride(A(c, 5)), gp(A(c, 6)), stride(A(c, 7)), A(c, 8)); }
BRIDGE(v_vDSP_vmaD) { vDSP_vmaD(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), stride(A(c, 3)), gp(A(c, 4)), stride(A(c, 5)), gp(A(c, 6)), stride(A(c, 7)), A(c, 8)); }
BRIDGE(v_vDSP_vmax) { vDSP_vmax(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), stride(A(c, 3)), gp(A(c, 4)), stride(A(c, 5)), A(c, 6)); }
BRIDGE(v_vDSP_vmaxD) { vDSP_vmaxD(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), stride(A(c, 3)), gp(A(c, 4)), stride(A(c, 5)), A(c, 6)); }
BRIDGE(v_vDSP_vmaxmg) { vDSP_vmaxmg(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), stride(A(c, 3)), gp(A(c, 4)), stride(A(c, 5)), A(c, 6)); }
BRIDGE(v_vDSP_vmaxmgD) { vDSP_vmaxmgD(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), stride(A(c, 3)), gp(A(c, 4)), stride(A(c, 5)), A(c, 6)); }
BRIDGE(v_vDSP_vmin) { vDSP_vmin(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), stride(A(c, 3)), gp(A(c, 4)), stride(A(c, 5)), A(c, 6)); }
BRIDGE(v_vDSP_vminD) { vDSP_vminD(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), stride(A(c, 3)), gp(A(c, 4)), stride(A(c, 5)), A(c, 6)); }
BRIDGE(v_vDSP_vminmg) { vDSP_vminmg(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), stride(A(c, 3)), gp(A(c, 4)), stride(A(c, 5)), A(c, 6)); }
BRIDGE(v_vDSP_vminmgD) { vDSP_vminmgD(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), stride(A(c, 3)), gp(A(c, 4)), stride(A(c, 5)), A(c, 6)); }
BRIDGE(v_vDSP_vmma) { vDSP_vmma(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), stride(A(c, 3)), gp(A(c, 4)), stride(A(c, 5)), gp(A(c, 6)), stride(A(c, 7)), gp(A(c, 8)), stride(A(c, 9)), A(c, 10)); }
BRIDGE(v_vDSP_vmmaD) { vDSP_vmmaD(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), stride(A(c, 3)), gp(A(c, 4)), stride(A(c, 5)), gp(A(c, 6)), stride(A(c, 7)), gp(A(c, 8)), stride(A(c, 9)), A(c, 10)); }
BRIDGE(v_vDSP_vmmsb) { vDSP_vmmsb(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), stride(A(c, 3)), gp(A(c, 4)), stride(A(c, 5)), gp(A(c, 6)), stride(A(c, 7)), gp(A(c, 8)), stride(A(c, 9)), A(c, 10)); }
BRIDGE(v_vDSP_vmmsbD) { vDSP_vmmsbD(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), stride(A(c, 3)), gp(A(c, 4)), stride(A(c, 5)), gp(A(c, 6)), stride(A(c, 7)), gp(A(c, 8)), stride(A(c, 9)), A(c, 10)); }
BRIDGE(v_vDSP_vmsa) { vDSP_vmsa(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), stride(A(c, 3)), gp(A(c, 4)), gp(A(c, 5)), stride(A(c, 6)), A(c, 7)); }
BRIDGE(v_vDSP_vmsaD) { vDSP_vmsaD(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), stride(A(c, 3)), gp(A(c, 4)), gp(A(c, 5)), stride(A(c, 6)), A(c, 7)); }
BRIDGE(v_vDSP_vmsb) { vDSP_vmsb(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), stride(A(c, 3)), gp(A(c, 4)), stride(A(c, 5)), gp(A(c, 6)), stride(A(c, 7)), A(c, 8)); }
BRIDGE(v_vDSP_vmsbD) { vDSP_vmsbD(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), stride(A(c, 3)), gp(A(c, 4)), stride(A(c, 5)), gp(A(c, 6)), stride(A(c, 7)), A(c, 8)); }
BRIDGE(v_vDSP_vmul) { vDSP_vmul(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), stride(A(c, 3)), gp(A(c, 4)), stride(A(c, 5)), A(c, 6)); }
BRIDGE(v_vDSP_vmulD) { vDSP_vmulD(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), stride(A(c, 3)), gp(A(c, 4)), stride(A(c, 5)), A(c, 6)); }
BRIDGE(v_vDSP_vnabs) { vDSP_vnabs(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), stride(A(c, 3)), A(c, 4)); }
BRIDGE(v_vDSP_vnabsD) { vDSP_vnabsD(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), stride(A(c, 3)), A(c, 4)); }
BRIDGE(v_vDSP_vneg) { vDSP_vneg(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), stride(A(c, 3)), A(c, 4)); }
BRIDGE(v_vDSP_vnegD) { vDSP_vnegD(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), stride(A(c, 3)), A(c, 4)); }
BRIDGE(v_vDSP_vpoly) { vDSP_vpoly(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), stride(A(c, 3)), gp(A(c, 4)), stride(A(c, 5)), A(c, 6), A(c, 7)); }
BRIDGE(v_vDSP_vpolyD) { vDSP_vpolyD(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), stride(A(c, 3)), gp(A(c, 4)), stride(A(c, 5)), A(c, 6), A(c, 7)); }
BRIDGE(v_vDSP_vpythg) { vDSP_vpythg(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), stride(A(c, 3)), gp(A(c, 4)), stride(A(c, 5)), gp(A(c, 6)), stride(A(c, 7)), gp(A(c, 8)), stride(A(c, 9)), A(c, 10)); }
BRIDGE(v_vDSP_vpythgD) { vDSP_vpythgD(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), stride(A(c, 3)), gp(A(c, 4)), stride(A(c, 5)), gp(A(c, 6)), stride(A(c, 7)), gp(A(c, 8)), stride(A(c, 9)), A(c, 10)); }
BRIDGE(v_vDSP_vqint) { vDSP_vqint(gp(A(c, 0)), gp(A(c, 1)), stride(A(c, 2)), gp(A(c, 3)), stride(A(c, 4)), A(c, 5), A(c, 6)); }
BRIDGE(v_vDSP_vqintD) { vDSP_vqintD(gp(A(c, 0)), gp(A(c, 1)), stride(A(c, 2)), gp(A(c, 3)), stride(A(c, 4)), A(c, 5), A(c, 6)); }
BRIDGE(v_vDSP_vramp) { vDSP_vramp(gp(A(c, 0)), gp(A(c, 1)), gp(A(c, 2)), stride(A(c, 3)), A(c, 4)); }
BRIDGE(v_vDSP_vrampD) { vDSP_vrampD(gp(A(c, 0)), gp(A(c, 1)), gp(A(c, 2)), stride(A(c, 3)), A(c, 4)); }
BRIDGE(v_vDSP_vrsum) { vDSP_vrsum(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), gp(A(c, 3)), stride(A(c, 4)), A(c, 5)); }
BRIDGE(v_vDSP_vrsumD) { vDSP_vrsumD(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), gp(A(c, 3)), stride(A(c, 4)), A(c, 5)); }
BRIDGE(v_vDSP_vrvrs) { vDSP_vrvrs(gp(A(c, 0)), stride(A(c, 1)), A(c, 2)); }
BRIDGE(v_vDSP_vrvrsD) { vDSP_vrvrsD(gp(A(c, 0)), stride(A(c, 1)), A(c, 2)); }
BRIDGE(v_vDSP_vsadd) { vDSP_vsadd(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), gp(A(c, 3)), stride(A(c, 4)), A(c, 5)); }
BRIDGE(v_vDSP_vsaddD) { vDSP_vsaddD(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), gp(A(c, 3)), stride(A(c, 4)), A(c, 5)); }
BRIDGE(v_vDSP_vsaddi) { vDSP_vsaddi(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), gp(A(c, 3)), stride(A(c, 4)), A(c, 5)); }
BRIDGE(v_vDSP_vsbm) { vDSP_vsbm(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), stride(A(c, 3)), gp(A(c, 4)), stride(A(c, 5)), gp(A(c, 6)), stride(A(c, 7)), A(c, 8)); }
BRIDGE(v_vDSP_vsbmD) { vDSP_vsbmD(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), stride(A(c, 3)), gp(A(c, 4)), stride(A(c, 5)), gp(A(c, 6)), stride(A(c, 7)), A(c, 8)); }
BRIDGE(v_vDSP_vsbsbm) { vDSP_vsbsbm(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), stride(A(c, 3)), gp(A(c, 4)), stride(A(c, 5)), gp(A(c, 6)), stride(A(c, 7)), gp(A(c, 8)), stride(A(c, 9)), A(c, 10)); }
BRIDGE(v_vDSP_vsbsbmD) { vDSP_vsbsbmD(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), stride(A(c, 3)), gp(A(c, 4)), stride(A(c, 5)), gp(A(c, 6)), stride(A(c, 7)), gp(A(c, 8)), stride(A(c, 9)), A(c, 10)); }
BRIDGE(v_vDSP_vsbsm) { vDSP_vsbsm(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), stride(A(c, 3)), gp(A(c, 4)), gp(A(c, 5)), stride(A(c, 6)), A(c, 7)); }
BRIDGE(v_vDSP_vsbsmD) { vDSP_vsbsmD(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), stride(A(c, 3)), gp(A(c, 4)), gp(A(c, 5)), stride(A(c, 6)), A(c, 7)); }
BRIDGE(v_vDSP_vsdiv) { vDSP_vsdiv(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), gp(A(c, 3)), stride(A(c, 4)), A(c, 5)); }
BRIDGE(v_vDSP_vsdivD) { vDSP_vsdivD(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), gp(A(c, 3)), stride(A(c, 4)), A(c, 5)); }
BRIDGE(v_vDSP_vsdivi) { vDSP_vsdivi(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), gp(A(c, 3)), stride(A(c, 4)), A(c, 5)); }
BRIDGE(v_vDSP_vsimps) { vDSP_vsimps(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), gp(A(c, 3)), stride(A(c, 4)), A(c, 5)); }
BRIDGE(v_vDSP_vsimpsD) { vDSP_vsimpsD(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), gp(A(c, 3)), stride(A(c, 4)), A(c, 5)); }
BRIDGE(v_vDSP_vsma) { vDSP_vsma(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), gp(A(c, 3)), stride(A(c, 4)), gp(A(c, 5)), stride(A(c, 6)), A(c, 7)); }
BRIDGE(v_vDSP_vsmaD) { vDSP_vsmaD(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), gp(A(c, 3)), stride(A(c, 4)), gp(A(c, 5)), stride(A(c, 6)), A(c, 7)); }
BRIDGE(v_vDSP_vsmsa) { vDSP_vsmsa(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), gp(A(c, 3)), gp(A(c, 4)), stride(A(c, 5)), A(c, 6)); }
BRIDGE(v_vDSP_vsmsaD) { vDSP_vsmsaD(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), gp(A(c, 3)), gp(A(c, 4)), stride(A(c, 5)), A(c, 6)); }
BRIDGE(v_vDSP_vsmsb) { vDSP_vsmsb(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), gp(A(c, 3)), stride(A(c, 4)), gp(A(c, 5)), stride(A(c, 6)), A(c, 7)); }
BRIDGE(v_vDSP_vsmsbD) { vDSP_vsmsbD(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), gp(A(c, 3)), stride(A(c, 4)), gp(A(c, 5)), stride(A(c, 6)), A(c, 7)); }
BRIDGE(v_vDSP_vsmul) { vDSP_vsmul(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), gp(A(c, 3)), stride(A(c, 4)), A(c, 5)); }
BRIDGE(v_vDSP_vsmulD) { vDSP_vsmulD(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), gp(A(c, 3)), stride(A(c, 4)), A(c, 5)); }
BRIDGE(v_vDSP_vsort) { vDSP_vsort(gp(A(c, 0)), A(c, 1), (int)A(c, 2)); }
BRIDGE(v_vDSP_vsortD) { vDSP_vsortD(gp(A(c, 0)), A(c, 1), (int)A(c, 2)); }
BRIDGE(v_vDSP_vsorti) { vDSP_Length p1 = gr32(A(c, 1)); vDSP_Length p2 = gr32(A(c, 2)); vDSP_vsorti(gp(A(c, 0)), &p1, &p2, A(c, 3), (int)A(c, 4)); gw32(A(c, 1), (uint32_t)p1); gw32(A(c, 2), (uint32_t)p2); }
BRIDGE(v_vDSP_vsortiD) { vDSP_Length p1 = gr32(A(c, 1)); vDSP_Length p2 = gr32(A(c, 2)); vDSP_vsortiD(gp(A(c, 0)), &p1, &p2, A(c, 3), (int)A(c, 4)); gw32(A(c, 1), (uint32_t)p1); gw32(A(c, 2), (uint32_t)p2); }
BRIDGE(v_vDSP_vspdp) { vDSP_vspdp(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), stride(A(c, 3)), A(c, 4)); }
BRIDGE(v_vDSP_vsq) { vDSP_vsq(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), stride(A(c, 3)), A(c, 4)); }
BRIDGE(v_vDSP_vsqD) { vDSP_vsqD(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), stride(A(c, 3)), A(c, 4)); }
BRIDGE(v_vDSP_vssq) { vDSP_vssq(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), stride(A(c, 3)), A(c, 4)); }
BRIDGE(v_vDSP_vssqD) { vDSP_vssqD(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), stride(A(c, 3)), A(c, 4)); }
BRIDGE(v_vDSP_vsub) { vDSP_vsub(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), stride(A(c, 3)), gp(A(c, 4)), stride(A(c, 5)), A(c, 6)); }
BRIDGE(v_vDSP_vsubD) { vDSP_vsubD(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), stride(A(c, 3)), gp(A(c, 4)), stride(A(c, 5)), A(c, 6)); }
BRIDGE(v_vDSP_vswap) { vDSP_vswap(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), stride(A(c, 3)), A(c, 4)); }
BRIDGE(v_vDSP_vswapD) { vDSP_vswapD(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), stride(A(c, 3)), A(c, 4)); }
BRIDGE(v_vDSP_vswsum) { vDSP_vswsum(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), stride(A(c, 3)), A(c, 4), A(c, 5)); }
BRIDGE(v_vDSP_vswsumD) { vDSP_vswsumD(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), stride(A(c, 3)), A(c, 4), A(c, 5)); }
BRIDGE(v_vDSP_vtabi) { vDSP_vtabi(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), gp(A(c, 3)), gp(A(c, 4)), A(c, 5), gp(A(c, 6)), stride(A(c, 7)), A(c, 8)); }
BRIDGE(v_vDSP_vtabiD) { vDSP_vtabiD(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), gp(A(c, 3)), gp(A(c, 4)), A(c, 5), gp(A(c, 6)), stride(A(c, 7)), A(c, 8)); }
BRIDGE(v_vDSP_vthr) { vDSP_vthr(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), gp(A(c, 3)), stride(A(c, 4)), A(c, 5)); }
BRIDGE(v_vDSP_vthrD) { vDSP_vthrD(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), gp(A(c, 3)), stride(A(c, 4)), A(c, 5)); }
BRIDGE(v_vDSP_vthres) { vDSP_vthres(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), gp(A(c, 3)), stride(A(c, 4)), A(c, 5)); }
BRIDGE(v_vDSP_vthresD) { vDSP_vthresD(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), gp(A(c, 3)), stride(A(c, 4)), A(c, 5)); }
BRIDGE(v_vDSP_vthrsc) { vDSP_vthrsc(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), gp(A(c, 3)), gp(A(c, 4)), stride(A(c, 5)), A(c, 6)); }
BRIDGE(v_vDSP_vthrscD) { vDSP_vthrscD(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), gp(A(c, 3)), gp(A(c, 4)), stride(A(c, 5)), A(c, 6)); }
BRIDGE(v_vDSP_vtmerg) { vDSP_vtmerg(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), stride(A(c, 3)), gp(A(c, 4)), stride(A(c, 5)), A(c, 6)); }
BRIDGE(v_vDSP_vtmergD) { vDSP_vtmergD(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), stride(A(c, 3)), gp(A(c, 4)), stride(A(c, 5)), A(c, 6)); }
BRIDGE(v_vDSP_vtrapz) { vDSP_vtrapz(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), gp(A(c, 3)), stride(A(c, 4)), A(c, 5)); }
BRIDGE(v_vDSP_vtrapzD) { vDSP_vtrapzD(gp(A(c, 0)), stride(A(c, 1)), gp(A(c, 2)), gp(A(c, 3)), stride(A(c, 4)), A(c, 5)); }
BRIDGE(v_vDSP_wiener) { vDSP_wiener(A(c, 0), gp(A(c, 1)), gp(A(c, 2)), gp(A(c, 3)), gp(A(c, 4)), (int)A(c, 5), gp(A(c, 6))); }
BRIDGE(v_vDSP_wienerD) { vDSP_wienerD(A(c, 0), gp(A(c, 1)), gp(A(c, 2)), gp(A(c, 3)), gp(A(c, 4)), (int)A(c, 5), gp(A(c, 6))); }
BRIDGE(v_vDSP_zaspec) { DSPSplitComplex p0 = split(A(c, 0)); vDSP_zaspec(&p0, gp(A(c, 1)), A(c, 2)); }
BRIDGE(v_vDSP_zaspecD) { DSPDoubleSplitComplex p0 = split_double(A(c, 0)); vDSP_zaspecD(&p0, gp(A(c, 1)), A(c, 2)); }
BRIDGE(v_vDSP_zcoher) { DSPSplitComplex p2 = split(A(c, 2)); vDSP_zcoher(gp(A(c, 0)), gp(A(c, 1)), &p2, gp(A(c, 3)), A(c, 4)); }
BRIDGE(v_vDSP_zcoherD) { DSPDoubleSplitComplex p2 = split_double(A(c, 2)); vDSP_zcoherD(gp(A(c, 0)), gp(A(c, 1)), &p2, gp(A(c, 3)), A(c, 4)); }
BRIDGE(v_vDSP_zconv) { DSPSplitComplex p0 = split(A(c, 0)); DSPSplitComplex p2 = split(A(c, 2)); DSPSplitComplex p4 = split(A(c, 4)); vDSP_zconv(&p0, stride(A(c, 1)), &p2, stride(A(c, 3)), &p4, stride(A(c, 5)), A(c, 6), A(c, 7)); }
BRIDGE(v_vDSP_zconvD) { DSPDoubleSplitComplex p0 = split_double(A(c, 0)); DSPDoubleSplitComplex p2 = split_double(A(c, 2)); DSPDoubleSplitComplex p4 = split_double(A(c, 4)); vDSP_zconvD(&p0, stride(A(c, 1)), &p2, stride(A(c, 3)), &p4, stride(A(c, 5)), A(c, 6), A(c, 7)); }
BRIDGE(v_vDSP_zcspec) { DSPSplitComplex p0 = split(A(c, 0)); DSPSplitComplex p1 = split(A(c, 1)); DSPSplitComplex p2 = split(A(c, 2)); vDSP_zcspec(&p0, &p1, &p2, A(c, 3)); }
BRIDGE(v_vDSP_zcspecD) { DSPDoubleSplitComplex p0 = split_double(A(c, 0)); DSPDoubleSplitComplex p1 = split_double(A(c, 1)); DSPDoubleSplitComplex p2 = split_double(A(c, 2)); vDSP_zcspecD(&p0, &p1, &p2, A(c, 3)); }
BRIDGE(v_vDSP_zdotpr) { DSPSplitComplex p0 = split(A(c, 0)); DSPSplitComplex p2 = split(A(c, 2)); DSPSplitComplex p4 = split(A(c, 4)); vDSP_zdotpr(&p0, stride(A(c, 1)), &p2, stride(A(c, 3)), &p4, A(c, 5)); }
BRIDGE(v_vDSP_zdotprD) { DSPDoubleSplitComplex p0 = split_double(A(c, 0)); DSPDoubleSplitComplex p2 = split_double(A(c, 2)); DSPDoubleSplitComplex p4 = split_double(A(c, 4)); vDSP_zdotprD(&p0, stride(A(c, 1)), &p2, stride(A(c, 3)), &p4, A(c, 5)); }
BRIDGE(v_vDSP_zidotpr) { DSPSplitComplex p0 = split(A(c, 0)); DSPSplitComplex p2 = split(A(c, 2)); DSPSplitComplex p4 = split(A(c, 4)); vDSP_zidotpr(&p0, stride(A(c, 1)), &p2, stride(A(c, 3)), &p4, A(c, 5)); }
BRIDGE(v_vDSP_zidotprD) { DSPDoubleSplitComplex p0 = split_double(A(c, 0)); DSPDoubleSplitComplex p2 = split_double(A(c, 2)); DSPDoubleSplitComplex p4 = split_double(A(c, 4)); vDSP_zidotprD(&p0, stride(A(c, 1)), &p2, stride(A(c, 3)), &p4, A(c, 5)); }
BRIDGE(v_vDSP_zmma) { DSPSplitComplex p0 = split(A(c, 0)); DSPSplitComplex p2 = split(A(c, 2)); DSPSplitComplex p4 = split(A(c, 4)); DSPSplitComplex p6 = split(A(c, 6)); vDSP_zmma(&p0, stride(A(c, 1)), &p2, stride(A(c, 3)), &p4, stride(A(c, 5)), &p6, stride(A(c, 7)), A(c, 8), A(c, 9), A(c, 10)); }
BRIDGE(v_vDSP_zmmaD) { DSPDoubleSplitComplex p0 = split_double(A(c, 0)); DSPDoubleSplitComplex p2 = split_double(A(c, 2)); DSPDoubleSplitComplex p4 = split_double(A(c, 4)); DSPDoubleSplitComplex p6 = split_double(A(c, 6)); vDSP_zmmaD(&p0, stride(A(c, 1)), &p2, stride(A(c, 3)), &p4, stride(A(c, 5)), &p6, stride(A(c, 7)), A(c, 8), A(c, 9), A(c, 10)); }
BRIDGE(v_vDSP_zmms) { DSPSplitComplex p0 = split(A(c, 0)); DSPSplitComplex p2 = split(A(c, 2)); DSPSplitComplex p4 = split(A(c, 4)); DSPSplitComplex p6 = split(A(c, 6)); vDSP_zmms(&p0, stride(A(c, 1)), &p2, stride(A(c, 3)), &p4, stride(A(c, 5)), &p6, stride(A(c, 7)), A(c, 8), A(c, 9), A(c, 10)); }
BRIDGE(v_vDSP_zmmsD) { DSPDoubleSplitComplex p0 = split_double(A(c, 0)); DSPDoubleSplitComplex p2 = split_double(A(c, 2)); DSPDoubleSplitComplex p4 = split_double(A(c, 4)); DSPDoubleSplitComplex p6 = split_double(A(c, 6)); vDSP_zmmsD(&p0, stride(A(c, 1)), &p2, stride(A(c, 3)), &p4, stride(A(c, 5)), &p6, stride(A(c, 7)), A(c, 8), A(c, 9), A(c, 10)); }
BRIDGE(v_vDSP_zmmul) { DSPSplitComplex p0 = split(A(c, 0)); DSPSplitComplex p2 = split(A(c, 2)); DSPSplitComplex p4 = split(A(c, 4)); vDSP_zmmul(&p0, stride(A(c, 1)), &p2, stride(A(c, 3)), &p4, stride(A(c, 5)), A(c, 6), A(c, 7), A(c, 8)); }
BRIDGE(v_vDSP_zmmulD) { DSPDoubleSplitComplex p0 = split_double(A(c, 0)); DSPDoubleSplitComplex p2 = split_double(A(c, 2)); DSPDoubleSplitComplex p4 = split_double(A(c, 4)); vDSP_zmmulD(&p0, stride(A(c, 1)), &p2, stride(A(c, 3)), &p4, stride(A(c, 5)), A(c, 6), A(c, 7), A(c, 8)); }
BRIDGE(v_vDSP_zmsm) { DSPSplitComplex p0 = split(A(c, 0)); DSPSplitComplex p2 = split(A(c, 2)); DSPSplitComplex p4 = split(A(c, 4)); DSPSplitComplex p6 = split(A(c, 6)); vDSP_zmsm(&p0, stride(A(c, 1)), &p2, stride(A(c, 3)), &p4, stride(A(c, 5)), &p6, stride(A(c, 7)), A(c, 8), A(c, 9), A(c, 10)); }
BRIDGE(v_vDSP_zmsmD) { DSPDoubleSplitComplex p0 = split_double(A(c, 0)); DSPDoubleSplitComplex p2 = split_double(A(c, 2)); DSPDoubleSplitComplex p4 = split_double(A(c, 4)); DSPDoubleSplitComplex p6 = split_double(A(c, 6)); vDSP_zmsmD(&p0, stride(A(c, 1)), &p2, stride(A(c, 3)), &p4, stride(A(c, 5)), &p6, stride(A(c, 7)), A(c, 8), A(c, 9), A(c, 10)); }
BRIDGE(v_vDSP_zrdesamp) { DSPSplitComplex p0 = split(A(c, 0)); DSPSplitComplex p3 = split(A(c, 3)); vDSP_zrdesamp(&p0, stride(A(c, 1)), gp(A(c, 2)), &p3, A(c, 4), A(c, 5)); }
BRIDGE(v_vDSP_zrdesampD) { DSPDoubleSplitComplex p0 = split_double(A(c, 0)); DSPDoubleSplitComplex p3 = split_double(A(c, 3)); vDSP_zrdesampD(&p0, stride(A(c, 1)), gp(A(c, 2)), &p3, A(c, 4), A(c, 5)); }
BRIDGE(v_vDSP_zrdotpr) { DSPSplitComplex p0 = split(A(c, 0)); DSPSplitComplex p4 = split(A(c, 4)); vDSP_zrdotpr(&p0, stride(A(c, 1)), gp(A(c, 2)), stride(A(c, 3)), &p4, A(c, 5)); }
BRIDGE(v_vDSP_zrdotprD) { DSPDoubleSplitComplex p0 = split_double(A(c, 0)); DSPDoubleSplitComplex p4 = split_double(A(c, 4)); vDSP_zrdotprD(&p0, stride(A(c, 1)), gp(A(c, 2)), stride(A(c, 3)), &p4, A(c, 5)); }
BRIDGE(v_vDSP_zrvadd) { DSPSplitComplex p0 = split(A(c, 0)); DSPSplitComplex p4 = split(A(c, 4)); vDSP_zrvadd(&p0, stride(A(c, 1)), gp(A(c, 2)), stride(A(c, 3)), &p4, stride(A(c, 5)), A(c, 6)); }
BRIDGE(v_vDSP_zrvaddD) { DSPDoubleSplitComplex p0 = split_double(A(c, 0)); DSPDoubleSplitComplex p4 = split_double(A(c, 4)); vDSP_zrvaddD(&p0, stride(A(c, 1)), gp(A(c, 2)), stride(A(c, 3)), &p4, stride(A(c, 5)), A(c, 6)); }
BRIDGE(v_vDSP_zrvdiv) { DSPSplitComplex p0 = split(A(c, 0)); DSPSplitComplex p4 = split(A(c, 4)); vDSP_zrvdiv(&p0, stride(A(c, 1)), gp(A(c, 2)), stride(A(c, 3)), &p4, stride(A(c, 5)), A(c, 6)); }
BRIDGE(v_vDSP_zrvdivD) { DSPDoubleSplitComplex p0 = split_double(A(c, 0)); DSPDoubleSplitComplex p4 = split_double(A(c, 4)); vDSP_zrvdivD(&p0, stride(A(c, 1)), gp(A(c, 2)), stride(A(c, 3)), &p4, stride(A(c, 5)), A(c, 6)); }
BRIDGE(v_vDSP_zrvmul) { DSPSplitComplex p0 = split(A(c, 0)); DSPSplitComplex p4 = split(A(c, 4)); vDSP_zrvmul(&p0, stride(A(c, 1)), gp(A(c, 2)), stride(A(c, 3)), &p4, stride(A(c, 5)), A(c, 6)); }
BRIDGE(v_vDSP_zrvmulD) { DSPDoubleSplitComplex p0 = split_double(A(c, 0)); DSPDoubleSplitComplex p4 = split_double(A(c, 4)); vDSP_zrvmulD(&p0, stride(A(c, 1)), gp(A(c, 2)), stride(A(c, 3)), &p4, stride(A(c, 5)), A(c, 6)); }
BRIDGE(v_vDSP_zrvsub) { DSPSplitComplex p0 = split(A(c, 0)); DSPSplitComplex p4 = split(A(c, 4)); vDSP_zrvsub(&p0, stride(A(c, 1)), gp(A(c, 2)), stride(A(c, 3)), &p4, stride(A(c, 5)), A(c, 6)); }
BRIDGE(v_vDSP_zrvsubD) { DSPDoubleSplitComplex p0 = split_double(A(c, 0)); DSPDoubleSplitComplex p4 = split_double(A(c, 4)); vDSP_zrvsubD(&p0, stride(A(c, 1)), gp(A(c, 2)), stride(A(c, 3)), &p4, stride(A(c, 5)), A(c, 6)); }
BRIDGE(v_vDSP_ztoc) { DSPSplitComplex p0 = split(A(c, 0)); vDSP_ztoc(&p0, stride(A(c, 1)), gp(A(c, 2)), stride(A(c, 3)), A(c, 4)); }
BRIDGE(v_vDSP_ztocD) { DSPDoubleSplitComplex p0 = split_double(A(c, 0)); vDSP_ztocD(&p0, stride(A(c, 1)), gp(A(c, 2)), stride(A(c, 3)), A(c, 4)); }
BRIDGE(v_vDSP_ztrans) { DSPSplitComplex p1 = split(A(c, 1)); DSPSplitComplex p2 = split(A(c, 2)); vDSP_ztrans(gp(A(c, 0)), &p1, &p2, A(c, 3)); }
BRIDGE(v_vDSP_ztransD) { DSPDoubleSplitComplex p1 = split_double(A(c, 1)); DSPDoubleSplitComplex p2 = split_double(A(c, 2)); vDSP_ztransD(gp(A(c, 0)), &p1, &p2, A(c, 3)); }
BRIDGE(v_vDSP_zvabs) { DSPSplitComplex p0 = split(A(c, 0)); vDSP_zvabs(&p0, stride(A(c, 1)), gp(A(c, 2)), stride(A(c, 3)), A(c, 4)); }
BRIDGE(v_vDSP_zvabsD) { DSPDoubleSplitComplex p0 = split_double(A(c, 0)); vDSP_zvabsD(&p0, stride(A(c, 1)), gp(A(c, 2)), stride(A(c, 3)), A(c, 4)); }
BRIDGE(v_vDSP_zvadd) { DSPSplitComplex p0 = split(A(c, 0)); DSPSplitComplex p2 = split(A(c, 2)); DSPSplitComplex p4 = split(A(c, 4)); vDSP_zvadd(&p0, stride(A(c, 1)), &p2, stride(A(c, 3)), &p4, stride(A(c, 5)), A(c, 6)); }
BRIDGE(v_vDSP_zvaddD) { DSPDoubleSplitComplex p0 = split_double(A(c, 0)); DSPDoubleSplitComplex p2 = split_double(A(c, 2)); DSPDoubleSplitComplex p4 = split_double(A(c, 4)); vDSP_zvaddD(&p0, stride(A(c, 1)), &p2, stride(A(c, 3)), &p4, stride(A(c, 5)), A(c, 6)); }
BRIDGE(v_vDSP_zvcma) { DSPSplitComplex p0 = split(A(c, 0)); DSPSplitComplex p2 = split(A(c, 2)); DSPSplitComplex p4 = split(A(c, 4)); DSPSplitComplex p6 = split(A(c, 6)); vDSP_zvcma(&p0, stride(A(c, 1)), &p2, stride(A(c, 3)), &p4, stride(A(c, 5)), &p6, stride(A(c, 7)), A(c, 8)); }
BRIDGE(v_vDSP_zvcmaD) { DSPDoubleSplitComplex p0 = split_double(A(c, 0)); DSPDoubleSplitComplex p2 = split_double(A(c, 2)); DSPDoubleSplitComplex p4 = split_double(A(c, 4)); DSPDoubleSplitComplex p6 = split_double(A(c, 6)); vDSP_zvcmaD(&p0, stride(A(c, 1)), &p2, stride(A(c, 3)), &p4, stride(A(c, 5)), &p6, stride(A(c, 7)), A(c, 8)); }
BRIDGE(v_vDSP_zvcmul) { DSPSplitComplex p0 = split(A(c, 0)); DSPSplitComplex p2 = split(A(c, 2)); DSPSplitComplex p4 = split(A(c, 4)); vDSP_zvcmul(&p0, stride(A(c, 1)), &p2, stride(A(c, 3)), &p4, stride(A(c, 5)), A(c, 6)); }
BRIDGE(v_vDSP_zvcmulD) { DSPDoubleSplitComplex p0 = split_double(A(c, 0)); DSPDoubleSplitComplex p2 = split_double(A(c, 2)); DSPDoubleSplitComplex p4 = split_double(A(c, 4)); vDSP_zvcmulD(&p0, stride(A(c, 1)), &p2, stride(A(c, 3)), &p4, stride(A(c, 5)), A(c, 6)); }
BRIDGE(v_vDSP_zvconj) { DSPSplitComplex p0 = split(A(c, 0)); DSPSplitComplex p2 = split(A(c, 2)); vDSP_zvconj(&p0, stride(A(c, 1)), &p2, stride(A(c, 3)), A(c, 4)); }
BRIDGE(v_vDSP_zvconjD) { DSPDoubleSplitComplex p0 = split_double(A(c, 0)); DSPDoubleSplitComplex p2 = split_double(A(c, 2)); vDSP_zvconjD(&p0, stride(A(c, 1)), &p2, stride(A(c, 3)), A(c, 4)); }
BRIDGE(v_vDSP_zvdiv) { DSPSplitComplex p0 = split(A(c, 0)); DSPSplitComplex p2 = split(A(c, 2)); DSPSplitComplex p4 = split(A(c, 4)); vDSP_zvdiv(&p0, stride(A(c, 1)), &p2, stride(A(c, 3)), &p4, stride(A(c, 5)), A(c, 6)); }
BRIDGE(v_vDSP_zvdivD) { DSPDoubleSplitComplex p0 = split_double(A(c, 0)); DSPDoubleSplitComplex p2 = split_double(A(c, 2)); DSPDoubleSplitComplex p4 = split_double(A(c, 4)); vDSP_zvdivD(&p0, stride(A(c, 1)), &p2, stride(A(c, 3)), &p4, stride(A(c, 5)), A(c, 6)); }
BRIDGE(v_vDSP_zvfill) { DSPSplitComplex p0 = split(A(c, 0)); DSPSplitComplex p1 = split(A(c, 1)); vDSP_zvfill(&p0, &p1, stride(A(c, 2)), A(c, 3)); }
BRIDGE(v_vDSP_zvfillD) { DSPDoubleSplitComplex p0 = split_double(A(c, 0)); DSPDoubleSplitComplex p1 = split_double(A(c, 1)); vDSP_zvfillD(&p0, &p1, stride(A(c, 2)), A(c, 3)); }
BRIDGE(v_vDSP_zvmags) { DSPSplitComplex p0 = split(A(c, 0)); vDSP_zvmags(&p0, stride(A(c, 1)), gp(A(c, 2)), stride(A(c, 3)), A(c, 4)); }
BRIDGE(v_vDSP_zvmagsD) { DSPDoubleSplitComplex p0 = split_double(A(c, 0)); vDSP_zvmagsD(&p0, stride(A(c, 1)), gp(A(c, 2)), stride(A(c, 3)), A(c, 4)); }
BRIDGE(v_vDSP_zvmgsa) { DSPSplitComplex p0 = split(A(c, 0)); vDSP_zvmgsa(&p0, stride(A(c, 1)), gp(A(c, 2)), stride(A(c, 3)), gp(A(c, 4)), stride(A(c, 5)), A(c, 6)); }
BRIDGE(v_vDSP_zvmgsaD) { DSPDoubleSplitComplex p0 = split_double(A(c, 0)); vDSP_zvmgsaD(&p0, stride(A(c, 1)), gp(A(c, 2)), stride(A(c, 3)), gp(A(c, 4)), stride(A(c, 5)), A(c, 6)); }
BRIDGE(v_vDSP_zvmov) { DSPSplitComplex p0 = split(A(c, 0)); DSPSplitComplex p2 = split(A(c, 2)); vDSP_zvmov(&p0, stride(A(c, 1)), &p2, stride(A(c, 3)), A(c, 4)); }
BRIDGE(v_vDSP_zvmovD) { DSPDoubleSplitComplex p0 = split_double(A(c, 0)); DSPDoubleSplitComplex p2 = split_double(A(c, 2)); vDSP_zvmovD(&p0, stride(A(c, 1)), &p2, stride(A(c, 3)), A(c, 4)); }
BRIDGE(v_vDSP_zvmul) { DSPSplitComplex p0 = split(A(c, 0)); DSPSplitComplex p2 = split(A(c, 2)); DSPSplitComplex p4 = split(A(c, 4)); vDSP_zvmul(&p0, stride(A(c, 1)), &p2, stride(A(c, 3)), &p4, stride(A(c, 5)), A(c, 6), (int)A(c, 7)); }
BRIDGE(v_vDSP_zvmulD) { DSPDoubleSplitComplex p0 = split_double(A(c, 0)); DSPDoubleSplitComplex p2 = split_double(A(c, 2)); DSPDoubleSplitComplex p4 = split_double(A(c, 4)); vDSP_zvmulD(&p0, stride(A(c, 1)), &p2, stride(A(c, 3)), &p4, stride(A(c, 5)), A(c, 6), (int)A(c, 7)); }
BRIDGE(v_vDSP_zvneg) { DSPSplitComplex p0 = split(A(c, 0)); DSPSplitComplex p2 = split(A(c, 2)); vDSP_zvneg(&p0, stride(A(c, 1)), &p2, stride(A(c, 3)), A(c, 4)); }
BRIDGE(v_vDSP_zvnegD) { DSPDoubleSplitComplex p0 = split_double(A(c, 0)); DSPDoubleSplitComplex p2 = split_double(A(c, 2)); vDSP_zvnegD(&p0, stride(A(c, 1)), &p2, stride(A(c, 3)), A(c, 4)); }
BRIDGE(v_vDSP_zvphas) { DSPSplitComplex p0 = split(A(c, 0)); vDSP_zvphas(&p0, stride(A(c, 1)), gp(A(c, 2)), stride(A(c, 3)), A(c, 4)); }
BRIDGE(v_vDSP_zvphasD) { DSPDoubleSplitComplex p0 = split_double(A(c, 0)); vDSP_zvphasD(&p0, stride(A(c, 1)), gp(A(c, 2)), stride(A(c, 3)), A(c, 4)); }
BRIDGE(v_vDSP_zvsma) { DSPSplitComplex p0 = split(A(c, 0)); DSPSplitComplex p2 = split(A(c, 2)); DSPSplitComplex p3 = split(A(c, 3)); DSPSplitComplex p5 = split(A(c, 5)); vDSP_zvsma(&p0, stride(A(c, 1)), &p2, &p3, stride(A(c, 4)), &p5, stride(A(c, 6)), A(c, 7)); }
BRIDGE(v_vDSP_zvsmaD) { DSPDoubleSplitComplex p0 = split_double(A(c, 0)); DSPDoubleSplitComplex p2 = split_double(A(c, 2)); DSPDoubleSplitComplex p3 = split_double(A(c, 3)); DSPDoubleSplitComplex p5 = split_double(A(c, 5)); vDSP_zvsmaD(&p0, stride(A(c, 1)), &p2, &p3, stride(A(c, 4)), &p5, stride(A(c, 6)), A(c, 7)); }
BRIDGE(v_vDSP_zvsub) { DSPSplitComplex p0 = split(A(c, 0)); DSPSplitComplex p2 = split(A(c, 2)); DSPSplitComplex p4 = split(A(c, 4)); vDSP_zvsub(&p0, stride(A(c, 1)), &p2, stride(A(c, 3)), &p4, stride(A(c, 5)), A(c, 6)); }
BRIDGE(v_vDSP_zvsubD) { DSPDoubleSplitComplex p0 = split_double(A(c, 0)); DSPDoubleSplitComplex p2 = split_double(A(c, 2)); DSPDoubleSplitComplex p4 = split_double(A(c, 4)); vDSP_zvsubD(&p0, stride(A(c, 1)), &p2, stride(A(c, 3)), &p4, stride(A(c, 5)), A(c, 6)); }
BRIDGE(v_vDSP_zvzsml) { DSPSplitComplex p0 = split(A(c, 0)); DSPSplitComplex p2 = split(A(c, 2)); DSPSplitComplex p3 = split(A(c, 3)); vDSP_zvzsml(&p0, stride(A(c, 1)), &p2, &p3, stride(A(c, 4)), A(c, 5)); }
BRIDGE(v_vDSP_zvzsmlD) { DSPDoubleSplitComplex p0 = split_double(A(c, 0)); DSPDoubleSplitComplex p2 = split_double(A(c, 2)); DSPDoubleSplitComplex p3 = split_double(A(c, 3)); vDSP_zvzsmlD(&p0, stride(A(c, 1)), &p2, &p3, stride(A(c, 4)), A(c, 5)); }
BRIDGE(v_vvacos) { vvacos(gp(A(c, 0)), gp(A(c, 1)), gp(A(c, 2))); }
BRIDGE(v_vvacosf) { vvacosf(gp(A(c, 0)), gp(A(c, 1)), gp(A(c, 2))); }
BRIDGE(v_vvacosh) { vvacosh(gp(A(c, 0)), gp(A(c, 1)), gp(A(c, 2))); }
BRIDGE(v_vvacoshf) { vvacoshf(gp(A(c, 0)), gp(A(c, 1)), gp(A(c, 2))); }
BRIDGE(v_vvasin) { vvasin(gp(A(c, 0)), gp(A(c, 1)), gp(A(c, 2))); }
BRIDGE(v_vvasinf) { vvasinf(gp(A(c, 0)), gp(A(c, 1)), gp(A(c, 2))); }
BRIDGE(v_vvasinh) { vvasinh(gp(A(c, 0)), gp(A(c, 1)), gp(A(c, 2))); }
BRIDGE(v_vvasinhf) { vvasinhf(gp(A(c, 0)), gp(A(c, 1)), gp(A(c, 2))); }
BRIDGE(v_vvatan) { vvatan(gp(A(c, 0)), gp(A(c, 1)), gp(A(c, 2))); }
BRIDGE(v_vvatan2) { vvatan2(gp(A(c, 0)), gp(A(c, 1)), gp(A(c, 2)), gp(A(c, 3))); }
BRIDGE(v_vvatan2f) { vvatan2f(gp(A(c, 0)), gp(A(c, 1)), gp(A(c, 2)), gp(A(c, 3))); }
BRIDGE(v_vvatanf) { vvatanf(gp(A(c, 0)), gp(A(c, 1)), gp(A(c, 2))); }
BRIDGE(v_vvatanh) { vvatanh(gp(A(c, 0)), gp(A(c, 1)), gp(A(c, 2))); }
BRIDGE(v_vvatanhf) { vvatanhf(gp(A(c, 0)), gp(A(c, 1)), gp(A(c, 2))); }
BRIDGE(v_vvceil) { vvceil(gp(A(c, 0)), gp(A(c, 1)), gp(A(c, 2))); }
BRIDGE(v_vvceilf) { vvceilf(gp(A(c, 0)), gp(A(c, 1)), gp(A(c, 2))); }
BRIDGE(v_vvcopysignf) { vvcopysignf(gp(A(c, 0)), gp(A(c, 1)), gp(A(c, 2)), gp(A(c, 3))); }
BRIDGE(v_vvcos) { vvcos(gp(A(c, 0)), gp(A(c, 1)), gp(A(c, 2))); }
BRIDGE(v_vvcosf) { vvcosf(gp(A(c, 0)), gp(A(c, 1)), gp(A(c, 2))); }
BRIDGE(v_vvcosh) { vvcosh(gp(A(c, 0)), gp(A(c, 1)), gp(A(c, 2))); }
BRIDGE(v_vvcoshf) { vvcoshf(gp(A(c, 0)), gp(A(c, 1)), gp(A(c, 2))); }
BRIDGE(v_vvcosisin) { vvcosisin(gp(A(c, 0)), gp(A(c, 1)), gp(A(c, 2))); }
BRIDGE(v_vvcosisinf) { vvcosisinf(gp(A(c, 0)), gp(A(c, 1)), gp(A(c, 2))); }
BRIDGE(v_vvdiv) { vvdiv(gp(A(c, 0)), gp(A(c, 1)), gp(A(c, 2)), gp(A(c, 3))); }
BRIDGE(v_vvdivf) { vvdivf(gp(A(c, 0)), gp(A(c, 1)), gp(A(c, 2)), gp(A(c, 3))); }
BRIDGE(v_vvexp) { vvexp(gp(A(c, 0)), gp(A(c, 1)), gp(A(c, 2))); }
BRIDGE(v_vvexpf) { vvexpf(gp(A(c, 0)), gp(A(c, 1)), gp(A(c, 2))); }
BRIDGE(v_vvexpm1f) { vvexpm1f(gp(A(c, 0)), gp(A(c, 1)), gp(A(c, 2))); }
BRIDGE(v_vvfloor) { vvfloor(gp(A(c, 0)), gp(A(c, 1)), gp(A(c, 2))); }
BRIDGE(v_vvfloorf) { vvfloorf(gp(A(c, 0)), gp(A(c, 1)), gp(A(c, 2))); }
BRIDGE(v_vvfmodf) { vvfmodf(gp(A(c, 0)), gp(A(c, 1)), gp(A(c, 2)), gp(A(c, 3))); }
BRIDGE(v_vvint) { vvint(gp(A(c, 0)), gp(A(c, 1)), gp(A(c, 2))); }
BRIDGE(v_vvintf) { vvintf(gp(A(c, 0)), gp(A(c, 1)), gp(A(c, 2))); }
BRIDGE(v_vvlog) { vvlog(gp(A(c, 0)), gp(A(c, 1)), gp(A(c, 2))); }
BRIDGE(v_vvlog10) { vvlog10(gp(A(c, 0)), gp(A(c, 1)), gp(A(c, 2))); }
BRIDGE(v_vvlog10f) { vvlog10f(gp(A(c, 0)), gp(A(c, 1)), gp(A(c, 2))); }
BRIDGE(v_vvlog1pf) { vvlog1pf(gp(A(c, 0)), gp(A(c, 1)), gp(A(c, 2))); }
BRIDGE(v_vvlogbf) { vvlogbf(gp(A(c, 0)), gp(A(c, 1)), gp(A(c, 2))); }
BRIDGE(v_vvlogf) { vvlogf(gp(A(c, 0)), gp(A(c, 1)), gp(A(c, 2))); }
BRIDGE(v_vvnextafterf) { vvnextafterf(gp(A(c, 0)), gp(A(c, 1)), gp(A(c, 2)), gp(A(c, 3))); }
BRIDGE(v_vvnint) { vvnint(gp(A(c, 0)), gp(A(c, 1)), gp(A(c, 2))); }
BRIDGE(v_vvnintf) { vvnintf(gp(A(c, 0)), gp(A(c, 1)), gp(A(c, 2))); }
BRIDGE(v_vvpow) { vvpow(gp(A(c, 0)), gp(A(c, 1)), gp(A(c, 2)), gp(A(c, 3))); }
BRIDGE(v_vvpowf) { vvpowf(gp(A(c, 0)), gp(A(c, 1)), gp(A(c, 2)), gp(A(c, 3))); }
BRIDGE(v_vvrec) { vvrec(gp(A(c, 0)), gp(A(c, 1)), gp(A(c, 2))); }
BRIDGE(v_vvrecf) { vvrecf(gp(A(c, 0)), gp(A(c, 1)), gp(A(c, 2))); }
BRIDGE(v_vvremainderf) { vvremainderf(gp(A(c, 0)), gp(A(c, 1)), gp(A(c, 2)), gp(A(c, 3))); }
BRIDGE(v_vvrsqrt) { vvrsqrt(gp(A(c, 0)), gp(A(c, 1)), gp(A(c, 2))); }
BRIDGE(v_vvrsqrtf) { vvrsqrtf(gp(A(c, 0)), gp(A(c, 1)), gp(A(c, 2))); }
BRIDGE(v_vvsin) { vvsin(gp(A(c, 0)), gp(A(c, 1)), gp(A(c, 2))); }
BRIDGE(v_vvsincos) { vvsincos(gp(A(c, 0)), gp(A(c, 1)), gp(A(c, 2)), gp(A(c, 3))); }
BRIDGE(v_vvsincosf) { vvsincosf(gp(A(c, 0)), gp(A(c, 1)), gp(A(c, 2)), gp(A(c, 3))); }
BRIDGE(v_vvsinf) { vvsinf(gp(A(c, 0)), gp(A(c, 1)), gp(A(c, 2))); }
BRIDGE(v_vvsinh) { vvsinh(gp(A(c, 0)), gp(A(c, 1)), gp(A(c, 2))); }
BRIDGE(v_vvsinhf) { vvsinhf(gp(A(c, 0)), gp(A(c, 1)), gp(A(c, 2))); }
BRIDGE(v_vvsqrt) { vvsqrt(gp(A(c, 0)), gp(A(c, 1)), gp(A(c, 2))); }
BRIDGE(v_vvsqrtf) { vvsqrtf(gp(A(c, 0)), gp(A(c, 1)), gp(A(c, 2))); }
BRIDGE(v_vvtan) { vvtan(gp(A(c, 0)), gp(A(c, 1)), gp(A(c, 2))); }
BRIDGE(v_vvtanf) { vvtanf(gp(A(c, 0)), gp(A(c, 1)), gp(A(c, 2))); }
BRIDGE(v_vvtanh) { vvtanh(gp(A(c, 0)), gp(A(c, 1)), gp(A(c, 2))); }
BRIDGE(v_vvtanhf) { vvtanhf(gp(A(c, 0)), gp(A(c, 1)), gp(A(c, 2))); }

static const struct bridge_def generated[] = {
    BFN("_catlas_caxpby", v_catlas_caxpby),
    BFN("_catlas_cset", v_catlas_cset),
    BFN("_catlas_daxpby", v_catlas_daxpby),
    BFN("_catlas_dset", v_catlas_dset),
    BFN("_catlas_saxpby", v_catlas_saxpby),
    BFN("_catlas_sset", v_catlas_sset),
    BFN("_catlas_zaxpby", v_catlas_zaxpby),
    BFN("_catlas_zset", v_catlas_zset),
    BFN("_cblas_caxpy", v_cblas_caxpy),
    BFN("_cblas_ccopy", v_cblas_ccopy),
    BFN("_cblas_cdotc_sub", v_cblas_cdotc_sub),
    BFN("_cblas_cdotu_sub", v_cblas_cdotu_sub),
    BFN("_cblas_cgbmv", v_cblas_cgbmv),
    BFN("_cblas_cgemm", v_cblas_cgemm),
    BFN("_cblas_cgemv", v_cblas_cgemv),
    BFN("_cblas_cgerc", v_cblas_cgerc),
    BFN("_cblas_cgeru", v_cblas_cgeru),
    BFN("_cblas_chbmv", v_cblas_chbmv),
    BFN("_cblas_chemm", v_cblas_chemm),
    BFN("_cblas_chemv", v_cblas_chemv),
    BFN("_cblas_cher", v_cblas_cher),
    BFN("_cblas_cher2", v_cblas_cher2),
    BFN("_cblas_cher2k", v_cblas_cher2k),
    BFN("_cblas_cherk", v_cblas_cherk),
    BFN("_cblas_chpmv", v_cblas_chpmv),
    BFN("_cblas_chpr", v_cblas_chpr),
    BFN("_cblas_chpr2", v_cblas_chpr2),
    BFN("_cblas_crotg", v_cblas_crotg),
    BFN("_cblas_cscal", v_cblas_cscal),
    BFN("_cblas_csrot", v_cblas_csrot),
    BFN("_cblas_csscal", v_cblas_csscal),
    BFN("_cblas_cswap", v_cblas_cswap),
    BFN("_cblas_csymm", v_cblas_csymm),
    BFN("_cblas_csyr2k", v_cblas_csyr2k),
    BFN("_cblas_csyrk", v_cblas_csyrk),
    BFN("_cblas_ctbmv", v_cblas_ctbmv),
    BFN("_cblas_ctbsv", v_cblas_ctbsv),
    BFN("_cblas_ctpmv", v_cblas_ctpmv),
    BFN("_cblas_ctpsv", v_cblas_ctpsv),
    BFN("_cblas_ctrmm", v_cblas_ctrmm),
    BFN("_cblas_ctrmv", v_cblas_ctrmv),
    BFN("_cblas_ctrsm", v_cblas_ctrsm),
    BFN("_cblas_ctrsv", v_cblas_ctrsv),
    BFN("_cblas_dasum", v_cblas_dasum),
    BFN("_cblas_daxpy", v_cblas_daxpy),
    BFN("_cblas_dcopy", v_cblas_dcopy),
    BFN("_cblas_ddot", v_cblas_ddot),
    BFN("_cblas_dgbmv", v_cblas_dgbmv),
    BFN("_cblas_dgemm", v_cblas_dgemm),
    BFN("_cblas_dgemv", v_cblas_dgemv),
    BFN("_cblas_dger", v_cblas_dger),
    BFN("_cblas_dnrm2", v_cblas_dnrm2),
    BFN("_cblas_drot", v_cblas_drot),
    BFN("_cblas_drotg", v_cblas_drotg),
    BFN("_cblas_drotm", v_cblas_drotm),
    BFN("_cblas_drotmg", v_cblas_drotmg),
    BFN("_cblas_dsbmv", v_cblas_dsbmv),
    BFN("_cblas_dscal", v_cblas_dscal),
    BFN("_cblas_dsdot", v_cblas_dsdot),
    BFN("_cblas_dspmv", v_cblas_dspmv),
    BFN("_cblas_dspr", v_cblas_dspr),
    BFN("_cblas_dspr2", v_cblas_dspr2),
    BFN("_cblas_dswap", v_cblas_dswap),
    BFN("_cblas_dsymm", v_cblas_dsymm),
    BFN("_cblas_dsymv", v_cblas_dsymv),
    BFN("_cblas_dsyr", v_cblas_dsyr),
    BFN("_cblas_dsyr2", v_cblas_dsyr2),
    BFN("_cblas_dsyr2k", v_cblas_dsyr2k),
    BFN("_cblas_dsyrk", v_cblas_dsyrk),
    BFN("_cblas_dtbmv", v_cblas_dtbmv),
    BFN("_cblas_dtbsv", v_cblas_dtbsv),
    BFN("_cblas_dtpmv", v_cblas_dtpmv),
    BFN("_cblas_dtpsv", v_cblas_dtpsv),
    BFN("_cblas_dtrmm", v_cblas_dtrmm),
    BFN("_cblas_dtrmv", v_cblas_dtrmv),
    BFN("_cblas_dtrsm", v_cblas_dtrsm),
    BFN("_cblas_dtrsv", v_cblas_dtrsv),
    BFN("_cblas_dzasum", v_cblas_dzasum),
    BFN("_cblas_dznrm2", v_cblas_dznrm2),
    BFN("_cblas_icamax", v_cblas_icamax),
    BFN("_cblas_idamax", v_cblas_idamax),
    BFN("_cblas_isamax", v_cblas_isamax),
    BFN("_cblas_izamax", v_cblas_izamax),
    BFN("_cblas_sasum", v_cblas_sasum),
    BFN("_cblas_saxpy", v_cblas_saxpy),
    BFN("_cblas_scasum", v_cblas_scasum),
    BFN("_cblas_scnrm2", v_cblas_scnrm2),
    BFN("_cblas_scopy", v_cblas_scopy),
    BFN("_cblas_sdot", v_cblas_sdot),
    BFN("_cblas_sdsdot", v_cblas_sdsdot),
    BFN("_cblas_sgbmv", v_cblas_sgbmv),
    BFN("_cblas_sgemm", v_cblas_sgemm),
    BFN("_cblas_sgemv", v_cblas_sgemv),
    BFN("_cblas_sger", v_cblas_sger),
    BFN("_cblas_snrm2", v_cblas_snrm2),
    BFN("_cblas_srot", v_cblas_srot),
    BFN("_cblas_srotg", v_cblas_srotg),
    BFN("_cblas_srotm", v_cblas_srotm),
    BFN("_cblas_srotmg", v_cblas_srotmg),
    BFN("_cblas_ssbmv", v_cblas_ssbmv),
    BFN("_cblas_sscal", v_cblas_sscal),
    BFN("_cblas_sspmv", v_cblas_sspmv),
    BFN("_cblas_sspr", v_cblas_sspr),
    BFN("_cblas_sspr2", v_cblas_sspr2),
    BFN("_cblas_sswap", v_cblas_sswap),
    BFN("_cblas_ssymm", v_cblas_ssymm),
    BFN("_cblas_ssymv", v_cblas_ssymv),
    BFN("_cblas_ssyr", v_cblas_ssyr),
    BFN("_cblas_ssyr2", v_cblas_ssyr2),
    BFN("_cblas_ssyr2k", v_cblas_ssyr2k),
    BFN("_cblas_ssyrk", v_cblas_ssyrk),
    BFN("_cblas_stbmv", v_cblas_stbmv),
    BFN("_cblas_stbsv", v_cblas_stbsv),
    BFN("_cblas_stpmv", v_cblas_stpmv),
    BFN("_cblas_stpsv", v_cblas_stpsv),
    BFN("_cblas_strmm", v_cblas_strmm),
    BFN("_cblas_strmv", v_cblas_strmv),
    BFN("_cblas_strsm", v_cblas_strsm),
    BFN("_cblas_strsv", v_cblas_strsv),
    BFN("_cblas_zaxpy", v_cblas_zaxpy),
    BFN("_cblas_zcopy", v_cblas_zcopy),
    BFN("_cblas_zdotc_sub", v_cblas_zdotc_sub),
    BFN("_cblas_zdotu_sub", v_cblas_zdotu_sub),
    BFN("_cblas_zdrot", v_cblas_zdrot),
    BFN("_cblas_zdscal", v_cblas_zdscal),
    BFN("_cblas_zgbmv", v_cblas_zgbmv),
    BFN("_cblas_zgemm", v_cblas_zgemm),
    BFN("_cblas_zgemv", v_cblas_zgemv),
    BFN("_cblas_zgerc", v_cblas_zgerc),
    BFN("_cblas_zgeru", v_cblas_zgeru),
    BFN("_cblas_zhbmv", v_cblas_zhbmv),
    BFN("_cblas_zhemm", v_cblas_zhemm),
    BFN("_cblas_zhemv", v_cblas_zhemv),
    BFN("_cblas_zher", v_cblas_zher),
    BFN("_cblas_zher2", v_cblas_zher2),
    BFN("_cblas_zher2k", v_cblas_zher2k),
    BFN("_cblas_zherk", v_cblas_zherk),
    BFN("_cblas_zhpmv", v_cblas_zhpmv),
    BFN("_cblas_zhpr", v_cblas_zhpr),
    BFN("_cblas_zhpr2", v_cblas_zhpr2),
    BFN("_cblas_zrotg", v_cblas_zrotg),
    BFN("_cblas_zscal", v_cblas_zscal),
    BFN("_cblas_zswap", v_cblas_zswap),
    BFN("_cblas_zsymm", v_cblas_zsymm),
    BFN("_cblas_zsyr2k", v_cblas_zsyr2k),
    BFN("_cblas_zsyrk", v_cblas_zsyrk),
    BFN("_cblas_ztbmv", v_cblas_ztbmv),
    BFN("_cblas_ztbsv", v_cblas_ztbsv),
    BFN("_cblas_ztpmv", v_cblas_ztpmv),
    BFN("_cblas_ztpsv", v_cblas_ztpsv),
    BFN("_cblas_ztrmm", v_cblas_ztrmm),
    BFN("_cblas_ztrmv", v_cblas_ztrmv),
    BFN("_cblas_ztrsm", v_cblas_ztrsm),
    BFN("_cblas_ztrsv", v_cblas_ztrsv),
    BFN("_vDSP_blkman_window", v_vDSP_blkman_window),
    BFN("_vDSP_blkman_windowD", v_vDSP_blkman_windowD),
    BFN("_vDSP_conv", v_vDSP_conv),
    BFN("_conv", v_vDSP_conv),
    BFN("_vDSP_convD", v_vDSP_convD),
    BFN("_convD", v_vDSP_convD),
    BFN("_vDSP_ctoz", v_vDSP_ctoz),
    BFN("_ctoz", v_vDSP_ctoz),
    BFN("_vDSP_ctozD", v_vDSP_ctozD),
    BFN("_ctozD", v_vDSP_ctozD),
    BFN("_vDSP_deq22", v_vDSP_deq22),
    BFN("_vDSP_deq22D", v_vDSP_deq22D),
    BFN("_vDSP_desamp", v_vDSP_desamp),
    BFN("_vDSP_desampD", v_vDSP_desampD),
    BFN("_vDSP_dotpr", v_vDSP_dotpr),
    BFN("_dotpr", v_vDSP_dotpr),
    BFN("_vDSP_dotprD", v_vDSP_dotprD),
    BFN("_dotprD", v_vDSP_dotprD),
    BFN("_vDSP_f3x3", v_vDSP_f3x3),
    BFN("_f3x3", v_vDSP_f3x3),
    BFN("_vDSP_f3x3D", v_vDSP_f3x3D),
    BFN("_f3x3D", v_vDSP_f3x3D),
    BFN("_vDSP_f5x5", v_vDSP_f5x5),
    BFN("_f5x5", v_vDSP_f5x5),
    BFN("_vDSP_f5x5D", v_vDSP_f5x5D),
    BFN("_f5x5D", v_vDSP_f5x5D),
    BFN("_vDSP_fft2d_zip", v_vDSP_fft2d_zip),
    BFN("_fft2d_zip", v_vDSP_fft2d_zip),
    BFN("_vDSP_fft2d_zipD", v_vDSP_fft2d_zipD),
    BFN("_fft2d_zipD", v_vDSP_fft2d_zipD),
    BFN("_vDSP_fft2d_zipt", v_vDSP_fft2d_zipt),
    BFN("_fft2d_zipt", v_vDSP_fft2d_zipt),
    BFN("_vDSP_fft2d_ziptD", v_vDSP_fft2d_ziptD),
    BFN("_fft2d_ziptD", v_vDSP_fft2d_ziptD),
    BFN("_vDSP_fft2d_zop", v_vDSP_fft2d_zop),
    BFN("_fft2d_zop", v_vDSP_fft2d_zop),
    BFN("_vDSP_fft2d_zopD", v_vDSP_fft2d_zopD),
    BFN("_fft2d_zopD", v_vDSP_fft2d_zopD),
    BFN("_vDSP_fft2d_zopt", v_vDSP_fft2d_zopt),
    BFN("_fft2d_zopt", v_vDSP_fft2d_zopt),
    BFN("_vDSP_fft2d_zoptD", v_vDSP_fft2d_zoptD),
    BFN("_fft2d_zoptD", v_vDSP_fft2d_zoptD),
    BFN("_vDSP_fft2d_zrip", v_vDSP_fft2d_zrip),
    BFN("_fft2d_zrip", v_vDSP_fft2d_zrip),
    BFN("_vDSP_fft2d_zripD", v_vDSP_fft2d_zripD),
    BFN("_fft2d_zripD", v_vDSP_fft2d_zripD),
    BFN("_vDSP_fft2d_zript", v_vDSP_fft2d_zript),
    BFN("_fft2d_zript", v_vDSP_fft2d_zript),
    BFN("_vDSP_fft2d_zriptD", v_vDSP_fft2d_zriptD),
    BFN("_fft2d_zriptD", v_vDSP_fft2d_zriptD),
    BFN("_vDSP_fft2d_zrop", v_vDSP_fft2d_zrop),
    BFN("_fft2d_zrop", v_vDSP_fft2d_zrop),
    BFN("_vDSP_fft2d_zropD", v_vDSP_fft2d_zropD),
    BFN("_fft2d_zropD", v_vDSP_fft2d_zropD),
    BFN("_vDSP_fft2d_zropt", v_vDSP_fft2d_zropt),
    BFN("_fft2d_zropt", v_vDSP_fft2d_zropt),
    BFN("_vDSP_fft2d_zroptD", v_vDSP_fft2d_zroptD),
    BFN("_fft2d_zroptD", v_vDSP_fft2d_zroptD),
    BFN("_vDSP_fft3_zop", v_vDSP_fft3_zop),
    BFN("_fft3_zop", v_vDSP_fft3_zop),
    BFN("_vDSP_fft3_zopD", v_vDSP_fft3_zopD),
    BFN("_fft3_zopD", v_vDSP_fft3_zopD),
    BFN("_vDSP_fft5_zop", v_vDSP_fft5_zop),
    BFN("_fft5_zop", v_vDSP_fft5_zop),
    BFN("_vDSP_fft5_zopD", v_vDSP_fft5_zopD),
    BFN("_fft5_zopD", v_vDSP_fft5_zopD),
    BFN("_vDSP_fft_zip", v_vDSP_fft_zip),
    BFN("_fft_zip", v_vDSP_fft_zip),
    BFN("_vDSP_fft_zipD", v_vDSP_fft_zipD),
    BFN("_fft_zipD", v_vDSP_fft_zipD),
    BFN("_vDSP_fft_zipt", v_vDSP_fft_zipt),
    BFN("_fft_zipt", v_vDSP_fft_zipt),
    BFN("_vDSP_fft_ziptD", v_vDSP_fft_ziptD),
    BFN("_fft_ziptD", v_vDSP_fft_ziptD),
    BFN("_vDSP_fft_zop", v_vDSP_fft_zop),
    BFN("_fft_zop", v_vDSP_fft_zop),
    BFN("_vDSP_fft_zopD", v_vDSP_fft_zopD),
    BFN("_fft_zopD", v_vDSP_fft_zopD),
    BFN("_vDSP_fft_zopt", v_vDSP_fft_zopt),
    BFN("_fft_zopt", v_vDSP_fft_zopt),
    BFN("_vDSP_fft_zoptD", v_vDSP_fft_zoptD),
    BFN("_fft_zoptD", v_vDSP_fft_zoptD),
    BFN("_vDSP_fft_zrip", v_vDSP_fft_zrip),
    BFN("_fft_zrip", v_vDSP_fft_zrip),
    BFN("_vDSP_fft_zripD", v_vDSP_fft_zripD),
    BFN("_fft_zripD", v_vDSP_fft_zripD),
    BFN("_vDSP_fft_zript", v_vDSP_fft_zript),
    BFN("_fft_zript", v_vDSP_fft_zript),
    BFN("_vDSP_fft_zriptD", v_vDSP_fft_zriptD),
    BFN("_fft_zriptD", v_vDSP_fft_zriptD),
    BFN("_vDSP_fft_zrop", v_vDSP_fft_zrop),
    BFN("_fft_zrop", v_vDSP_fft_zrop),
    BFN("_vDSP_fft_zropD", v_vDSP_fft_zropD),
    BFN("_fft_zropD", v_vDSP_fft_zropD),
    BFN("_vDSP_fft_zropt", v_vDSP_fft_zropt),
    BFN("_fft_zropt", v_vDSP_fft_zropt),
    BFN("_vDSP_fft_zroptD", v_vDSP_fft_zroptD),
    BFN("_fft_zroptD", v_vDSP_fft_zroptD),
    BFN("_vDSP_fftm_zip", v_vDSP_fftm_zip),
    BFN("_fftm_zip", v_vDSP_fftm_zip),
    BFN("_vDSP_fftm_zipD", v_vDSP_fftm_zipD),
    BFN("_fftm_zipD", v_vDSP_fftm_zipD),
    BFN("_vDSP_fftm_zipt", v_vDSP_fftm_zipt),
    BFN("_fftm_zipt", v_vDSP_fftm_zipt),
    BFN("_vDSP_fftm_ziptD", v_vDSP_fftm_ziptD),
    BFN("_fftm_ziptD", v_vDSP_fftm_ziptD),
    BFN("_vDSP_fftm_zop", v_vDSP_fftm_zop),
    BFN("_fftm_zop", v_vDSP_fftm_zop),
    BFN("_vDSP_fftm_zopD", v_vDSP_fftm_zopD),
    BFN("_fftm_zopD", v_vDSP_fftm_zopD),
    BFN("_vDSP_fftm_zopt", v_vDSP_fftm_zopt),
    BFN("_fftm_zopt", v_vDSP_fftm_zopt),
    BFN("_vDSP_fftm_zoptD", v_vDSP_fftm_zoptD),
    BFN("_fftm_zoptD", v_vDSP_fftm_zoptD),
    BFN("_vDSP_fftm_zrip", v_vDSP_fftm_zrip),
    BFN("_fftm_zrip", v_vDSP_fftm_zrip),
    BFN("_vDSP_fftm_zripD", v_vDSP_fftm_zripD),
    BFN("_fftm_zripD", v_vDSP_fftm_zripD),
    BFN("_vDSP_fftm_zript", v_vDSP_fftm_zript),
    BFN("_fftm_zript", v_vDSP_fftm_zript),
    BFN("_vDSP_fftm_zriptD", v_vDSP_fftm_zriptD),
    BFN("_fftm_zriptD", v_vDSP_fftm_zriptD),
    BFN("_vDSP_fftm_zrop", v_vDSP_fftm_zrop),
    BFN("_fftm_zrop", v_vDSP_fftm_zrop),
    BFN("_vDSP_fftm_zropD", v_vDSP_fftm_zropD),
    BFN("_fftm_zropD", v_vDSP_fftm_zropD),
    BFN("_vDSP_fftm_zropt", v_vDSP_fftm_zropt),
    BFN("_fftm_zropt", v_vDSP_fftm_zropt),
    BFN("_vDSP_fftm_zroptD", v_vDSP_fftm_zroptD),
    BFN("_fftm_zroptD", v_vDSP_fftm_zroptD),
    BFN("_vDSP_hamm_window", v_vDSP_hamm_window),
    BFN("_vDSP_hamm_windowD", v_vDSP_hamm_windowD),
    BFN("_vDSP_hann_window", v_vDSP_hann_window),
    BFN("_vDSP_hann_windowD", v_vDSP_hann_windowD),
    BFN("_vDSP_imgfir", v_vDSP_imgfir),
    BFN("_imgfir", v_vDSP_imgfir),
    BFN("_vDSP_imgfirD", v_vDSP_imgfirD),
    BFN("_imgfirD", v_vDSP_imgfirD),
    BFN("_vDSP_maxmgv", v_vDSP_maxmgv),
    BFN("_vDSP_maxmgvD", v_vDSP_maxmgvD),
    BFN("_vDSP_maxmgvi", v_vDSP_maxmgvi),
    BFN("_vDSP_maxmgviD", v_vDSP_maxmgviD),
    BFN("_vDSP_maxv", v_vDSP_maxv),
    BFN("_vDSP_maxvD", v_vDSP_maxvD),
    BFN("_vDSP_maxvi", v_vDSP_maxvi),
    BFN("_vDSP_maxviD", v_vDSP_maxviD),
    BFN("_vDSP_meamgv", v_vDSP_meamgv),
    BFN("_vDSP_meamgvD", v_vDSP_meamgvD),
    BFN("_vDSP_meanv", v_vDSP_meanv),
    BFN("_vDSP_meanvD", v_vDSP_meanvD),
    BFN("_vDSP_measqv", v_vDSP_measqv),
    BFN("_vDSP_measqvD", v_vDSP_measqvD),
    BFN("_vDSP_minmgv", v_vDSP_minmgv),
    BFN("_vDSP_minmgvD", v_vDSP_minmgvD),
    BFN("_vDSP_minmgvi", v_vDSP_minmgvi),
    BFN("_vDSP_minmgviD", v_vDSP_minmgviD),
    BFN("_vDSP_minv", v_vDSP_minv),
    BFN("_vDSP_minvD", v_vDSP_minvD),
    BFN("_vDSP_minvi", v_vDSP_minvi),
    BFN("_vDSP_minviD", v_vDSP_minviD),
    BFN("_vDSP_mmov", v_vDSP_mmov),
    BFN("_vDSP_mmovD", v_vDSP_mmovD),
    BFN("_vDSP_mmul", v_vDSP_mmul),
    BFN("_mmul", v_vDSP_mmul),
    BFN("_vDSP_mmulD", v_vDSP_mmulD),
    BFN("_mmulD", v_vDSP_mmulD),
    BFN("_vDSP_mtrans", v_vDSP_mtrans),
    BFN("_mtrans", v_vDSP_mtrans),
    BFN("_vDSP_mtransD", v_vDSP_mtransD),
    BFN("_mtransD", v_vDSP_mtransD),
    BFN("_vDSP_mvessq", v_vDSP_mvessq),
    BFN("_vDSP_mvessqD", v_vDSP_mvessqD),
    BFN("_vDSP_nzcros", v_vDSP_nzcros),
    BFN("_vDSP_nzcrosD", v_vDSP_nzcrosD),
    BFN("_vDSP_polar", v_vDSP_polar),
    BFN("_vDSP_polarD", v_vDSP_polarD),
    BFN("_vDSP_rect", v_vDSP_rect),
    BFN("_vDSP_rectD", v_vDSP_rectD),
    BFN("_vDSP_rmsqv", v_vDSP_rmsqv),
    BFN("_vDSP_rmsqvD", v_vDSP_rmsqvD),
    BFN("_vDSP_svdiv", v_vDSP_svdiv),
    BFN("_vDSP_svdivD", v_vDSP_svdivD),
    BFN("_vDSP_sve", v_vDSP_sve),
    BFN("_vDSP_sveD", v_vDSP_sveD),
    BFN("_vDSP_svemg", v_vDSP_svemg),
    BFN("_vDSP_svemgD", v_vDSP_svemgD),
    BFN("_vDSP_svesq", v_vDSP_svesq),
    BFN("_vDSP_svesqD", v_vDSP_svesqD),
    BFN("_vDSP_svs", v_vDSP_svs),
    BFN("_vDSP_svsD", v_vDSP_svsD),
    BFN("_vDSP_vaam", v_vDSP_vaam),
    BFN("_vDSP_vaamD", v_vDSP_vaamD),
    BFN("_vDSP_vabs", v_vDSP_vabs),
    BFN("_vDSP_vabsD", v_vDSP_vabsD),
    BFN("_vDSP_vabsi", v_vDSP_vabsi),
    BFN("_vDSP_vadd", v_vDSP_vadd),
    BFN("_vadd", v_vDSP_vadd),
    BFN("_vDSP_vaddD", v_vDSP_vaddD),
    BFN("_vaddD", v_vDSP_vaddD),
    BFN("_vDSP_vam", v_vDSP_vam),
    BFN("_vam", v_vDSP_vam),
    BFN("_vDSP_vamD", v_vDSP_vamD),
    BFN("_vamD", v_vDSP_vamD),
    BFN("_vDSP_vasbm", v_vDSP_vasbm),
    BFN("_vDSP_vasbmD", v_vDSP_vasbmD),
    BFN("_vDSP_vasm", v_vDSP_vasm),
    BFN("_vDSP_vasmD", v_vDSP_vasmD),
    BFN("_vDSP_vavlin", v_vDSP_vavlin),
    BFN("_vDSP_vavlinD", v_vDSP_vavlinD),
    BFN("_vDSP_vclip", v_vDSP_vclip),
    BFN("_vDSP_vclipD", v_vDSP_vclipD),
    BFN("_vDSP_vclipc", v_vDSP_vclipc),
    BFN("_vDSP_vclipcD", v_vDSP_vclipcD),
    BFN("_vDSP_vclr", v_vDSP_vclr),
    BFN("_vDSP_vclrD", v_vDSP_vclrD),
    BFN("_vDSP_vcmprs", v_vDSP_vcmprs),
    BFN("_vDSP_vcmprsD", v_vDSP_vcmprsD),
    BFN("_vDSP_vdbcon", v_vDSP_vdbcon),
    BFN("_vDSP_vdbconD", v_vDSP_vdbconD),
    BFN("_vDSP_vdist", v_vDSP_vdist),
    BFN("_vDSP_vdistD", v_vDSP_vdistD),
    BFN("_vDSP_vdiv", v_vDSP_vdiv),
    BFN("_vDSP_vdivD", v_vDSP_vdivD),
    BFN("_vDSP_vdivi", v_vDSP_vdivi),
    BFN("_vDSP_vdpsp", v_vDSP_vdpsp),
    BFN("_vDSP_venvlp", v_vDSP_venvlp),
    BFN("_vDSP_venvlpD", v_vDSP_venvlpD),
    BFN("_vDSP_veqvi", v_vDSP_veqvi),
    BFN("_vDSP_vfill", v_vDSP_vfill),
    BFN("_vDSP_vfillD", v_vDSP_vfillD),
    BFN("_vDSP_vfilli", v_vDSP_vfilli),
    BFN("_vDSP_vfix16", v_vDSP_vfix16),
    BFN("_vDSP_vfix16D", v_vDSP_vfix16D),
    BFN("_vDSP_vfix32", v_vDSP_vfix32),
    BFN("_vDSP_vfix32D", v_vDSP_vfix32D),
    BFN("_vDSP_vfix8", v_vDSP_vfix8),
    BFN("_vDSP_vfix8D", v_vDSP_vfix8D),
    BFN("_vDSP_vfixr16", v_vDSP_vfixr16),
    BFN("_vDSP_vfixr16D", v_vDSP_vfixr16D),
    BFN("_vDSP_vfixr32", v_vDSP_vfixr32),
    BFN("_vDSP_vfixr32D", v_vDSP_vfixr32D),
    BFN("_vDSP_vfixr8", v_vDSP_vfixr8),
    BFN("_vDSP_vfixr8D", v_vDSP_vfixr8D),
    BFN("_vDSP_vfixru16", v_vDSP_vfixru16),
    BFN("_vDSP_vfixru16D", v_vDSP_vfixru16D),
    BFN("_vDSP_vfixru32", v_vDSP_vfixru32),
    BFN("_vDSP_vfixru32D", v_vDSP_vfixru32D),
    BFN("_vDSP_vfixru8", v_vDSP_vfixru8),
    BFN("_vDSP_vfixru8D", v_vDSP_vfixru8D),
    BFN("_vDSP_vfixu16", v_vDSP_vfixu16),
    BFN("_vDSP_vfixu16D", v_vDSP_vfixu16D),
    BFN("_vDSP_vfixu32", v_vDSP_vfixu32),
    BFN("_vDSP_vfixu32D", v_vDSP_vfixu32D),
    BFN("_vDSP_vfixu8", v_vDSP_vfixu8),
    BFN("_vDSP_vfixu8D", v_vDSP_vfixu8D),
    BFN("_vDSP_vflt16", v_vDSP_vflt16),
    BFN("_vDSP_vflt16D", v_vDSP_vflt16D),
    BFN("_vDSP_vflt32", v_vDSP_vflt32),
    BFN("_vDSP_vflt32D", v_vDSP_vflt32D),
    BFN("_vDSP_vflt8", v_vDSP_vflt8),
    BFN("_vDSP_vflt8D", v_vDSP_vflt8D),
    BFN("_vDSP_vfltu16", v_vDSP_vfltu16),
    BFN("_vDSP_vfltu16D", v_vDSP_vfltu16D),
    BFN("_vDSP_vfltu32", v_vDSP_vfltu32),
    BFN("_vDSP_vfltu32D", v_vDSP_vfltu32D),
    BFN("_vDSP_vfltu8", v_vDSP_vfltu8),
    BFN("_vDSP_vfltu8D", v_vDSP_vfltu8D),
    BFN("_vDSP_vfrac", v_vDSP_vfrac),
    BFN("_vDSP_vfracD", v_vDSP_vfracD),
    BFN("_vDSP_vgathr", v_vDSP_vgathr),
    BFN("_vDSP_vgathrD", v_vDSP_vgathrD),
    BFN("_vDSP_vgen", v_vDSP_vgen),
    BFN("_vDSP_vgenD", v_vDSP_vgenD),
    BFN("_vDSP_vgenp", v_vDSP_vgenp),
    BFN("_vDSP_vgenpD", v_vDSP_vgenpD),
    BFN("_vDSP_viclip", v_vDSP_viclip),
    BFN("_vDSP_viclipD", v_vDSP_viclipD),
    BFN("_vDSP_vindex", v_vDSP_vindex),
    BFN("_vDSP_vindexD", v_vDSP_vindexD),
    BFN("_vDSP_vintb", v_vDSP_vintb),
    BFN("_vDSP_vintbD", v_vDSP_vintbD),
    BFN("_vDSP_vlim", v_vDSP_vlim),
    BFN("_vDSP_vlimD", v_vDSP_vlimD),
    BFN("_vDSP_vlint", v_vDSP_vlint),
    BFN("_vDSP_vlintD", v_vDSP_vlintD),
    BFN("_vDSP_vma", v_vDSP_vma),
    BFN("_vDSP_vmaD", v_vDSP_vmaD),
    BFN("_vDSP_vmax", v_vDSP_vmax),
    BFN("_vDSP_vmaxD", v_vDSP_vmaxD),
    BFN("_vDSP_vmaxmg", v_vDSP_vmaxmg),
    BFN("_vDSP_vmaxmgD", v_vDSP_vmaxmgD),
    BFN("_vDSP_vmin", v_vDSP_vmin),
    BFN("_vDSP_vminD", v_vDSP_vminD),
    BFN("_vDSP_vminmg", v_vDSP_vminmg),
    BFN("_vDSP_vminmgD", v_vDSP_vminmgD),
    BFN("_vDSP_vmma", v_vDSP_vmma),
    BFN("_vDSP_vmmaD", v_vDSP_vmmaD),
    BFN("_vDSP_vmmsb", v_vDSP_vmmsb),
    BFN("_vDSP_vmmsbD", v_vDSP_vmmsbD),
    BFN("_vDSP_vmsa", v_vDSP_vmsa),
    BFN("_vDSP_vmsaD", v_vDSP_vmsaD),
    BFN("_vDSP_vmsb", v_vDSP_vmsb),
    BFN("_vDSP_vmsbD", v_vDSP_vmsbD),
    BFN("_vDSP_vmul", v_vDSP_vmul),
    BFN("_vmul", v_vDSP_vmul),
    BFN("_vDSP_vmulD", v_vDSP_vmulD),
    BFN("_vmulD", v_vDSP_vmulD),
    BFN("_vDSP_vnabs", v_vDSP_vnabs),
    BFN("_vDSP_vnabsD", v_vDSP_vnabsD),
    BFN("_vDSP_vneg", v_vDSP_vneg),
    BFN("_vDSP_vnegD", v_vDSP_vnegD),
    BFN("_vDSP_vpoly", v_vDSP_vpoly),
    BFN("_vDSP_vpolyD", v_vDSP_vpolyD),
    BFN("_vDSP_vpythg", v_vDSP_vpythg),
    BFN("_vDSP_vpythgD", v_vDSP_vpythgD),
    BFN("_vDSP_vqint", v_vDSP_vqint),
    BFN("_vDSP_vqintD", v_vDSP_vqintD),
    BFN("_vDSP_vramp", v_vDSP_vramp),
    BFN("_vDSP_vrampD", v_vDSP_vrampD),
    BFN("_vDSP_vrsum", v_vDSP_vrsum),
    BFN("_vDSP_vrsumD", v_vDSP_vrsumD),
    BFN("_vDSP_vrvrs", v_vDSP_vrvrs),
    BFN("_vDSP_vrvrsD", v_vDSP_vrvrsD),
    BFN("_vDSP_vsadd", v_vDSP_vsadd),
    BFN("_vDSP_vsaddD", v_vDSP_vsaddD),
    BFN("_vDSP_vsaddi", v_vDSP_vsaddi),
    BFN("_vDSP_vsbm", v_vDSP_vsbm),
    BFN("_vDSP_vsbmD", v_vDSP_vsbmD),
    BFN("_vDSP_vsbsbm", v_vDSP_vsbsbm),
    BFN("_vDSP_vsbsbmD", v_vDSP_vsbsbmD),
    BFN("_vDSP_vsbsm", v_vDSP_vsbsm),
    BFN("_vDSP_vsbsmD", v_vDSP_vsbsmD),
    BFN("_vDSP_vsdiv", v_vDSP_vsdiv),
    BFN("_vDSP_vsdivD", v_vDSP_vsdivD),
    BFN("_vDSP_vsdivi", v_vDSP_vsdivi),
    BFN("_vDSP_vsimps", v_vDSP_vsimps),
    BFN("_vDSP_vsimpsD", v_vDSP_vsimpsD),
    BFN("_vDSP_vsma", v_vDSP_vsma),
    BFN("_vDSP_vsmaD", v_vDSP_vsmaD),
    BFN("_vDSP_vsmsa", v_vDSP_vsmsa),
    BFN("_vDSP_vsmsaD", v_vDSP_vsmsaD),
    BFN("_vDSP_vsmsb", v_vDSP_vsmsb),
    BFN("_vDSP_vsmsbD", v_vDSP_vsmsbD),
    BFN("_vDSP_vsmul", v_vDSP_vsmul),
    BFN("_vsmul", v_vDSP_vsmul),
    BFN("_vDSP_vsmulD", v_vDSP_vsmulD),
    BFN("_vsmulD", v_vDSP_vsmulD),
    BFN("_vDSP_vsort", v_vDSP_vsort),
    BFN("_vDSP_vsortD", v_vDSP_vsortD),
    BFN("_vDSP_vsorti", v_vDSP_vsorti),
    BFN("_vDSP_vsortiD", v_vDSP_vsortiD),
    BFN("_vDSP_vspdp", v_vDSP_vspdp),
    BFN("_vDSP_vsq", v_vDSP_vsq),
    BFN("_vsq", v_vDSP_vsq),
    BFN("_vDSP_vsqD", v_vDSP_vsqD),
    BFN("_vsqD", v_vDSP_vsqD),
    BFN("_vDSP_vssq", v_vDSP_vssq),
    BFN("_vssq", v_vDSP_vssq),
    BFN("_vDSP_vssqD", v_vDSP_vssqD),
    BFN("_vssqD", v_vDSP_vssqD),
    BFN("_vDSP_vsub", v_vDSP_vsub),
    BFN("_vsub", v_vDSP_vsub),
    BFN("_vDSP_vsubD", v_vDSP_vsubD),
    BFN("_vsubD", v_vDSP_vsubD),
    BFN("_vDSP_vswap", v_vDSP_vswap),
    BFN("_vDSP_vswapD", v_vDSP_vswapD),
    BFN("_vDSP_vswsum", v_vDSP_vswsum),
    BFN("_vDSP_vswsumD", v_vDSP_vswsumD),
    BFN("_vDSP_vtabi", v_vDSP_vtabi),
    BFN("_vDSP_vtabiD", v_vDSP_vtabiD),
    BFN("_vDSP_vthr", v_vDSP_vthr),
    BFN("_vDSP_vthrD", v_vDSP_vthrD),
    BFN("_vDSP_vthres", v_vDSP_vthres),
    BFN("_vDSP_vthresD", v_vDSP_vthresD),
    BFN("_vDSP_vthrsc", v_vDSP_vthrsc),
    BFN("_vDSP_vthrscD", v_vDSP_vthrscD),
    BFN("_vDSP_vtmerg", v_vDSP_vtmerg),
    BFN("_vDSP_vtmergD", v_vDSP_vtmergD),
    BFN("_vDSP_vtrapz", v_vDSP_vtrapz),
    BFN("_vDSP_vtrapzD", v_vDSP_vtrapzD),
    BFN("_vDSP_wiener", v_vDSP_wiener),
    BFN("_vDSP_wienerD", v_vDSP_wienerD),
    BFN("_vDSP_zaspec", v_vDSP_zaspec),
    BFN("_vDSP_zaspecD", v_vDSP_zaspecD),
    BFN("_vDSP_zcoher", v_vDSP_zcoher),
    BFN("_vDSP_zcoherD", v_vDSP_zcoherD),
    BFN("_vDSP_zconv", v_vDSP_zconv),
    BFN("_zconv", v_vDSP_zconv),
    BFN("_vDSP_zconvD", v_vDSP_zconvD),
    BFN("_zconvD", v_vDSP_zconvD),
    BFN("_vDSP_zcspec", v_vDSP_zcspec),
    BFN("_vDSP_zcspecD", v_vDSP_zcspecD),
    BFN("_vDSP_zdotpr", v_vDSP_zdotpr),
    BFN("_zdotpr", v_vDSP_zdotpr),
    BFN("_vDSP_zdotprD", v_vDSP_zdotprD),
    BFN("_zdotprD", v_vDSP_zdotprD),
    BFN("_vDSP_zidotpr", v_vDSP_zidotpr),
    BFN("_zidotpr", v_vDSP_zidotpr),
    BFN("_vDSP_zidotprD", v_vDSP_zidotprD),
    BFN("_zidotprD", v_vDSP_zidotprD),
    BFN("_vDSP_zmma", v_vDSP_zmma),
    BFN("_zmma", v_vDSP_zmma),
    BFN("_vDSP_zmmaD", v_vDSP_zmmaD),
    BFN("_zmmaD", v_vDSP_zmmaD),
    BFN("_vDSP_zmms", v_vDSP_zmms),
    BFN("_zmms", v_vDSP_zmms),
    BFN("_vDSP_zmmsD", v_vDSP_zmmsD),
    BFN("_zmmsD", v_vDSP_zmmsD),
    BFN("_vDSP_zmmul", v_vDSP_zmmul),
    BFN("_zmmul", v_vDSP_zmmul),
    BFN("_vDSP_zmmulD", v_vDSP_zmmulD),
    BFN("_zmmulD", v_vDSP_zmmulD),
    BFN("_vDSP_zmsm", v_vDSP_zmsm),
    BFN("_zmsm", v_vDSP_zmsm),
    BFN("_vDSP_zmsmD", v_vDSP_zmsmD),
    BFN("_zmsmD", v_vDSP_zmsmD),
    BFN("_vDSP_zrdesamp", v_vDSP_zrdesamp),
    BFN("_vDSP_zrdesampD", v_vDSP_zrdesampD),
    BFN("_vDSP_zrdotpr", v_vDSP_zrdotpr),
    BFN("_zrdotpr", v_vDSP_zrdotpr),
    BFN("_vDSP_zrdotprD", v_vDSP_zrdotprD),
    BFN("_zrdotprD", v_vDSP_zrdotprD),
    BFN("_vDSP_zrvadd", v_vDSP_zrvadd),
    BFN("_zrvadd", v_vDSP_zrvadd),
    BFN("_vDSP_zrvaddD", v_vDSP_zrvaddD),
    BFN("_zrvaddD", v_vDSP_zrvaddD),
    BFN("_vDSP_zrvdiv", v_vDSP_zrvdiv),
    BFN("_vDSP_zrvdivD", v_vDSP_zrvdivD),
    BFN("_vDSP_zrvmul", v_vDSP_zrvmul),
    BFN("_zrvmul", v_vDSP_zrvmul),
    BFN("_vDSP_zrvmulD", v_vDSP_zrvmulD),
    BFN("_zrvmulD", v_vDSP_zrvmulD),
    BFN("_vDSP_zrvsub", v_vDSP_zrvsub),
    BFN("_zrvsub", v_vDSP_zrvsub),
    BFN("_vDSP_zrvsubD", v_vDSP_zrvsubD),
    BFN("_zrvsubD", v_vDSP_zrvsubD),
    BFN("_vDSP_ztoc", v_vDSP_ztoc),
    BFN("_ztoc", v_vDSP_ztoc),
    BFN("_vDSP_ztocD", v_vDSP_ztocD),
    BFN("_ztocD", v_vDSP_ztocD),
    BFN("_vDSP_ztrans", v_vDSP_ztrans),
    BFN("_vDSP_ztransD", v_vDSP_ztransD),
    BFN("_vDSP_zvabs", v_vDSP_zvabs),
    BFN("_vDSP_zvabsD", v_vDSP_zvabsD),
    BFN("_vDSP_zvadd", v_vDSP_zvadd),
    BFN("_zvadd", v_vDSP_zvadd),
    BFN("_vDSP_zvaddD", v_vDSP_zvaddD),
    BFN("_zvaddD", v_vDSP_zvaddD),
    BFN("_vDSP_zvcma", v_vDSP_zvcma),
    BFN("_zvcma", v_vDSP_zvcma),
    BFN("_vDSP_zvcmaD", v_vDSP_zvcmaD),
    BFN("_zvcmaD", v_vDSP_zvcmaD),
    BFN("_vDSP_zvcmul", v_vDSP_zvcmul),
    BFN("_vDSP_zvcmulD", v_vDSP_zvcmulD),
    BFN("_vDSP_zvconj", v_vDSP_zvconj),
    BFN("_vDSP_zvconjD", v_vDSP_zvconjD),
    BFN("_vDSP_zvdiv", v_vDSP_zvdiv),
    BFN("_vDSP_zvdivD", v_vDSP_zvdivD),
    BFN("_vDSP_zvfill", v_vDSP_zvfill),
    BFN("_vDSP_zvfillD", v_vDSP_zvfillD),
    BFN("_vDSP_zvmags", v_vDSP_zvmags),
    BFN("_vDSP_zvmagsD", v_vDSP_zvmagsD),
    BFN("_vDSP_zvmgsa", v_vDSP_zvmgsa),
    BFN("_vDSP_zvmgsaD", v_vDSP_zvmgsaD),
    BFN("_vDSP_zvmov", v_vDSP_zvmov),
    BFN("_vDSP_zvmovD", v_vDSP_zvmovD),
    BFN("_vDSP_zvmul", v_vDSP_zvmul),
    BFN("_zvmul", v_vDSP_zvmul),
    BFN("_vDSP_zvmulD", v_vDSP_zvmulD),
    BFN("_zvmulD", v_vDSP_zvmulD),
    BFN("_vDSP_zvneg", v_vDSP_zvneg),
    BFN("_vDSP_zvnegD", v_vDSP_zvnegD),
    BFN("_vDSP_zvphas", v_vDSP_zvphas),
    BFN("_vDSP_zvphasD", v_vDSP_zvphasD),
    BFN("_vDSP_zvsma", v_vDSP_zvsma),
    BFN("_vDSP_zvsmaD", v_vDSP_zvsmaD),
    BFN("_vDSP_zvsub", v_vDSP_zvsub),
    BFN("_zvsub", v_vDSP_zvsub),
    BFN("_vDSP_zvsubD", v_vDSP_zvsubD),
    BFN("_zvsubD", v_vDSP_zvsubD),
    BFN("_vDSP_zvzsml", v_vDSP_zvzsml),
    BFN("_vDSP_zvzsmlD", v_vDSP_zvzsmlD),
    BFN("_vvacos", v_vvacos),
    BFN("_vvacosf", v_vvacosf),
    BFN("_vvacosh", v_vvacosh),
    BFN("_vvacoshf", v_vvacoshf),
    BFN("_vvasin", v_vvasin),
    BFN("_vvasinf", v_vvasinf),
    BFN("_vvasinh", v_vvasinh),
    BFN("_vvasinhf", v_vvasinhf),
    BFN("_vvatan", v_vvatan),
    BFN("_vvatan2", v_vvatan2),
    BFN("_vvatan2f", v_vvatan2f),
    BFN("_vvatanf", v_vvatanf),
    BFN("_vvatanh", v_vvatanh),
    BFN("_vvatanhf", v_vvatanhf),
    BFN("_vvceil", v_vvceil),
    BFN("_vvceilf", v_vvceilf),
    BFN("_vvcopysignf", v_vvcopysignf),
    BFN("_vvcos", v_vvcos),
    BFN("_vvcosf", v_vvcosf),
    BFN("_vvcosh", v_vvcosh),
    BFN("_vvcoshf", v_vvcoshf),
    BFN("_vvcosisin", v_vvcosisin),
    BFN("_vvcosisinf", v_vvcosisinf),
    BFN("_vvdiv", v_vvdiv),
    BFN("_vvdivf", v_vvdivf),
    BFN("_vvexp", v_vvexp),
    BFN("_vvexpf", v_vvexpf),
    BFN("_vvexpm1f", v_vvexpm1f),
    BFN("_vvfloor", v_vvfloor),
    BFN("_vvfloorf", v_vvfloorf),
    BFN("_vvfmodf", v_vvfmodf),
    BFN("_vvint", v_vvint),
    BFN("_vvintf", v_vvintf),
    BFN("_vvlog", v_vvlog),
    BFN("_vvlog10", v_vvlog10),
    BFN("_vvlog10f", v_vvlog10f),
    BFN("_vvlog1pf", v_vvlog1pf),
    BFN("_vvlogbf", v_vvlogbf),
    BFN("_vvlogf", v_vvlogf),
    BFN("_vvnextafterf", v_vvnextafterf),
    BFN("_vvnint", v_vvnint),
    BFN("_vvnintf", v_vvnintf),
    BFN("_vvpow", v_vvpow),
    BFN("_vvpowf", v_vvpowf),
    BFN("_vvrec", v_vvrec),
    BFN("_vvrecf", v_vvrecf),
    BFN("_vvremainderf", v_vvremainderf),
    BFN("_vvrsqrt", v_vvrsqrt),
    BFN("_vvrsqrtf", v_vvrsqrtf),
    BFN("_vvsin", v_vvsin),
    BFN("_vvsincos", v_vvsincos),
    BFN("_vvsincosf", v_vvsincosf),
    BFN("_vvsinf", v_vvsinf),
    BFN("_vvsinh", v_vvsinh),
    BFN("_vvsinhf", v_vvsinhf),
    BFN("_vvsqrt", v_vvsqrt),
    BFN("_vvsqrtf", v_vvsqrtf),
    BFN("_vvtan", v_vvtan),
    BFN("_vvtanf", v_vvtanf),
    BFN("_vvtanh", v_vvtanh),
    BFN("_vvtanhf", v_vvtanhf),
};

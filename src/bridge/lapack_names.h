/* LAPACK and the BLAS under their Fortran names, by what they return and where they take a function */
#define LAPACK_PLAIN(L) \
    L(caxpy) L(cbdsqr) L(ccopy) L(cdotc) L(cdotu) L(cgbbrd) L(cgbcon) L(cgbequ) L(cgbmv) L(cgbrfs) L(cgbsv) L(cgbsvx) L(cgbtf2) L(cgbtrf) L(cgbtrs) \
    L(cgebak) L(cgebal) L(cgebd2) L(cgebrd) L(cgecon) L(cgeequ) L(cgeev) L(cgeevx) L(cgegs) L(cgegv) L(cgehd2) L(cgehrd) L(cgelq2) L(cgelqf) L(cgels) \
    L(cgelsd) L(cgelss) L(cgelsx) L(cgelsy) L(cgemm) L(cgemv) L(cgeql2) L(cgeqlf) L(cgeqp3) L(cgeqpf) L(cgeqr2) L(cgeqrf) L(cgerc) L(cgerfs) L(cgerq2) \
    L(cgerqf) L(cgeru) L(cgesc2) L(cgesdd) L(cgesv) L(cgesvd) L(cgesvx) L(cgetc2) L(cgetf2) L(cgetrf) L(cgetri) L(cgetrs) L(cggbak) L(cggbal) L(cggev) \
    L(cggevx) L(cggglm) L(cgghrd) L(cgglse) L(cggqrf) L(cggrqf) L(cggsvd) L(cggsvp) L(cgtcon) L(cgtrfs) L(cgtsv) L(cgtsvx) L(cgttrf) L(cgttrs) L(cgtts2) \
    L(chbev) L(chbevd) L(chbevx) L(chbgst) L(chbgv) L(chbgvd) L(chbgvx) L(chbmv) L(chbtrd) L(checon) L(cheev) L(cheevd) L(cheevr) L(cheevx) L(chegs2) \
    L(chegst) L(chegv) L(chegvd) L(chegvx) L(chemm) L(chemv) L(cher2) L(cher2k) L(cher) L(cherfs) L(cherk) L(chesv) L(chesvx) L(chetd2) L(chetf2) \
    L(chetrd) L(chetrf) L(chetri) L(chetrs) L(chgeqz) L(chpcon) L(chpev) L(chpevd) L(chpevx) L(chpgst) L(chpgv) L(chpgvd) L(chpgvx) L(chpmv) L(chpr2) \
    L(chpr) L(chprfs) L(chpsv) L(chpsvx) L(chptrd) L(chptrf) L(chptri) L(chptrs) L(chsein) L(chseqr) L(clabrd) L(clacgv) L(clacn2) L(clacon) L(clacp2) \
    L(clacpy) L(clacrm) L(clacrt) L(cladiv) L(claed0) L(claed7) L(claed8) L(claein) L(claesy) L(claev2) L(clag2z) L(clags2) L(clagtm) L(clahef) L(clahqr) \
    L(clahr2) L(clahrd) L(claic1) L(clals0) L(clalsa) L(clalsd) L(clapll) L(clapmt) L(claqgb) L(claqge) L(claqhb) L(claqhe) L(claqhp) L(claqp2) L(claqps) \
    L(claqr0) L(claqr1) L(claqr2) L(claqr3) L(claqr4) L(claqr5) L(claqsb) L(claqsp) L(claqsy) L(clar2v) L(clarcm) L(clarf) L(clarfb) L(clarfg) L(clarft) \
    L(clarfx) L(clargv) L(clarnv) L(clartg) L(clartv) L(clarz) L(clarzb) L(clarzt) L(clascl) L(claset) L(clasr) L(classq) L(claswp) L(clasyf) L(clatbs) \
    L(clatdf) L(clatps) L(clatrd) L(clatrs) L(clatrz) L(clatzm) L(clauu2) L(clauum) L(cpbcon) L(cpbequ) L(cpbrfs) L(cpbstf) L(cpbsv) L(cpbsvx) L(cpbtf2) \
    L(cpbtrf) L(cpbtrs) L(cpocon) L(cpoequ) L(cporfs) L(cposv) L(cposvx) L(cpotf2) L(cpotrf) L(cpotri) L(cpotrs) L(cppcon) L(cppequ) L(cpprfs) L(cppsv) \
    L(cppsvx) L(cpptrf) L(cpptri) L(cpptrs) L(cptcon) L(cpteqr) L(cptrfs) L(cptsv) L(cptsvx) L(cpttrf) L(cpttrs) L(cptts2) L(crot) L(crotg) L(cscal) \
    L(cspcon) L(cspmv) L(cspr) L(csprfs) L(cspsv) L(cspsvx) L(csptrf) L(csptri) L(csptrs) L(csrot) L(csrscl) L(csscal) L(cstedc) L(cstegr) L(cstein) \
    L(cstemr) L(csteqr) L(cswap) L(csycon) L(csymm) L(csymv) L(csyr2k) L(csyr) L(csyrfs) L(csyrk) L(csysv) L(csysvx) L(csytf2) L(csytrf) L(csytri) \
    L(csytrs) L(ctbcon) L(ctbmv) L(ctbrfs) L(ctbsv) L(ctbtrs) L(ctgevc) L(ctgex2) L(ctgexc) L(ctgsen) L(ctgsja) L(ctgsna) L(ctgsy2) L(ctgsyl) L(ctpcon) \
    L(ctpmv) L(ctprfs) L(ctpsv) L(ctptri) L(ctptrs) L(ctrcon) L(ctrevc) L(ctrexc) L(ctrmm) L(ctrmv) L(ctrrfs) L(ctrsen) L(ctrsm) L(ctrsna) L(ctrsv) \
    L(ctrsyl) L(ctrti2) L(ctrtri) L(ctrtrs) L(ctzrqf) L(ctzrzf) L(cung2l) L(cung2r) L(cungbr) L(cunghr) L(cungl2) L(cunglq) L(cungql) L(cungqr) L(cungr2) \
    L(cungrq) L(cungtr) L(cunm2l) L(cunm2r) L(cunmbr) L(cunmhr) L(cunml2) L(cunmlq) L(cunmql) L(cunmqr) L(cunmr2) L(cunmr3) L(cunmrq) L(cunmrz) L(cunmtr) \
    L(cupgtr) L(cupmtr) L(daxpy) L(dbdsdc) L(dbdsqr) L(dcopy) L(ddisna) L(dgbbrd) L(dgbcon) L(dgbequ) L(dgbmv) L(dgbrfs) L(dgbsv) L(dgbsvx) L(dgbtf2) \
    L(dgbtrf) L(dgbtrs) L(dgebak) L(dgebal) L(dgebd2) L(dgebrd) L(dgecon) L(dgeequ) L(dgeev) L(dgeevx) L(dgegs) L(dgegv) L(dgehd2) L(dgehrd) L(dgelq2) \
    L(dgelqf) L(dgels) L(dgelsd) L(dgelss) L(dgelsx) L(dgelsy) L(dgemm) L(dgemv) L(dgeql2) L(dgeqlf) L(dgeqp3) L(dgeqpf) L(dgeqr2) L(dgeqrf) L(dger) \
    L(dgerfs) L(dgerq2) L(dgerqf) L(dgesc2) L(dgesdd) L(dgesv) L(dgesvd) L(dgesvx) L(dgetc2) L(dgetf2) L(dgetrf) L(dgetri) L(dgetrs) L(dggbak) L(dggbal) \
    L(dggev) L(dggevx) L(dggglm) L(dgghrd) L(dgglse) L(dggqrf) L(dggrqf) L(dggsvd) L(dggsvp) L(dgtcon) L(dgtrfs) L(dgtsv) L(dgtsvx) L(dgttrf) L(dgttrs) \
    L(dgtts2) L(dhgeqz) L(dhsein) L(dhseqr) L(disnan) L(dlabad) L(dlabrd) L(dlacn2) L(dlacon) L(dlacpy) L(dladiv) L(dlae2) L(dlaebz) L(dlaed0) L(dlaed1) L(dlaed2) \
    L(dlaed3) L(dlaed4) L(dlaed5) L(dlaed6) L(dlaed7) L(dlaed8) L(dlaed9) L(dlaeda) L(dlaein) L(dlaev2) L(dlaexc) L(dlag2) L(dlag2s) L(dlags2) L(dlagtf) \
    L(dlagtm) L(dlagts) L(dlagv2) L(dlahqr) L(dlahr2) L(dlahrd) L(dlaic1) L(dlaisnan) L(dlaln2) L(dlals0) L(dlalsa) L(dlalsd) L(dlamc1) L(dlamc2) L(dlamc4) L(dlamc5) \
    L(dlamrg) L(dlaneg) L(dlanv2) L(dlapll) L(dlapmt) L(dlaqgb) L(dlaqge) L(dlaqp2) L(dlaqps) L(dlaqr0) L(dlaqr1) L(dlaqr2) L(dlaqr3) L(dlaqr4) L(dlaqr5) L(dlaqsb) \
    L(dlaqsp) L(dlaqsy) L(dlaqtr) L(dlar2v) L(dlarf) L(dlarfb) L(dlarfg) L(dlarft) L(dlarfx) L(dlargv) L(dlarnv) L(dlarra) L(dlarrc) L(dlarrd) L(dlarrj) \
    L(dlarrk) L(dlarrr) L(dlartg) L(dlartv) L(dlaruv) L(dlarz) L(dlarzb) L(dlarzt) L(dlas2) L(dlascl) L(dlasd0) L(dlasd1) L(dlasd2) L(dlasd3) L(dlasd4) \
    L(dlasd5) L(dlasd6) L(dlasd7) L(dlasd8) L(dlasda) L(dlasdq) L(dlasdt) L(dlaset) L(dlasq1) L(dlasq2) L(dlasq5) L(dlasq6) L(dlasr) L(dlasrt) L(dlassq) \
    L(dlasv2) L(dlaswp) L(dlasy2) L(dlasyf) L(dlatbs) L(dlatdf) L(dlatps) L(dlatrd) L(dlatrs) L(dlatrz) L(dlatzm) L(dlauu2) L(dlauum) L(dopgtr) L(dopmtr) \
    L(dorg2l) L(dorg2r) L(dorgbr) L(dorghr) L(dorgl2) L(dorglq) L(dorgql) L(dorgqr) L(dorgr2) L(dorgrq) L(dorgtr) L(dorm2l) L(dorm2r) L(dormbr) L(dormhr) \
    L(dorml2) L(dormlq) L(dormql) L(dormqr) L(dormr2) L(dormr3) L(dormrq) L(dormrz) L(dormtr) L(dpbcon) L(dpbequ) L(dpbrfs) L(dpbstf) L(dpbsv) L(dpbsvx) \
    L(dpbtf2) L(dpbtrf) L(dpbtrs) L(dpocon) L(dpoequ) L(dporfs) L(dposv) L(dposvx) L(dpotf2) L(dpotrf) L(dpotri) L(dpotrs) L(dppcon) L(dppequ) L(dpprfs) \
    L(dppsv) L(dppsvx) L(dpptrf) L(dpptri) L(dpptrs) L(dptcon) L(dpteqr) L(dptrfs) L(dptsv) L(dptsvx) L(dpttrf) L(dpttrs) L(dptts2) L(drot) L(drotg) \
    L(drotm) L(drotmg) L(drscl) L(dsbev) L(dsbevd) L(dsbevx) L(dsbgst) L(dsbgv) L(dsbgvd) L(dsbgvx) L(dsbmv) L(dsbtrd) L(dscal) L(dsgesv) L(dspcon) \
    L(dspev) L(dspevd) L(dspevx) L(dspgst) L(dspgv) L(dspgvd) L(dspgvx) L(dspmv) L(dspr2) L(dspr) L(dsprfs) L(dspsv) L(dspsvx) L(dsptrd) L(dsptrf) \
    L(dsptri) L(dsptrs) L(dstebz) L(dstedc) L(dstegr) L(dstein) L(dstemr) L(dsteqr) L(dsterf) L(dstev) L(dstevd) L(dstevr) L(dstevx) L(dswap) L(dsycon) \
    L(dsyev) L(dsyevd) L(dsyevr) L(dsyevx) L(dsygs2) L(dsygst) L(dsygv) L(dsygvd) L(dsygvx) L(dsymm) L(dsymv) L(dsyr2) L(dsyr2k) L(dsyr) L(dsyrfs) \
    L(dsyrk) L(dsysv) L(dsysvx) L(dsytd2) L(dsytf2) L(dsytrd) L(dsytrf) L(dsytri) L(dsytrs) L(dtbcon) L(dtbmv) L(dtbrfs) L(dtbsv) L(dtbtrs) L(dtgevc) \
    L(dtgex2) L(dtgexc) L(dtgsen) L(dtgsja) L(dtgsna) L(dtgsy2) L(dtgsyl) L(dtpcon) L(dtpmv) L(dtprfs) L(dtpsv) L(dtptri) L(dtptrs) L(dtrcon) L(dtrevc) \
    L(dtrexc) L(dtrmm) L(dtrmv) L(dtrrfs) L(dtrsen) L(dtrsm) L(dtrsna) L(dtrsv) L(dtrsyl) L(dtrti2) L(dtrtri) L(dtrtrs) L(dtzrqf) L(dtzrzf) L(icamax) \
    L(icmax1) L(idamax) L(ieeeck) L(ilaenv) L(ilaver) L(iparmq) L(isamax) L(izamax) L(izmax1) L(lsame) L(lsamen) L(saxpy) L(sbdsdc) L(sbdsqr) L(scopy) L(sdisna) L(sgbbrd) L(sgbcon) L(sgbequ) \
    L(sgbmv) L(sgbrfs) L(sgbsv) L(sgbsvx) L(sgbtf2) L(sgbtrf) L(sgbtrs) L(sgebak) L(sgebal) L(sgebd2) L(sgebrd) L(sgecon) L(sgeequ) L(sgeev) L(sgeevx) \
    L(sgegs) L(sgegv) L(sgehd2) L(sgehrd) L(sgelq2) L(sgelqf) L(sgels) L(sgelsd) L(sgelss) L(sgelsx) L(sgelsy) L(sgemm) L(sgemv) L(sgeql2) L(sgeqlf) \
    L(sgeqp3) L(sgeqpf) L(sgeqr2) L(sgeqrf) L(sger) L(sgerfs) L(sgerq2) L(sgerqf) L(sgesc2) L(sgesdd) L(sgesv) L(sgesvd) L(sgesvx) L(sgetc2) L(sgetf2) \
    L(sgetrf) L(sgetri) L(sgetrs) L(sggbak) L(sggbal) L(sggev) L(sggevx) L(sggglm) L(sgghrd) L(sgglse) L(sggqrf) L(sggrqf) L(sggsvd) L(sggsvp) L(sgtcon) \
    L(sgtrfs) L(sgtsv) L(sgtsvx) L(sgttrf) L(sgttrs) L(sgtts2) L(shgeqz) L(shsein) L(shseqr) L(sisnan) L(slabad) L(slabrd) L(slacn2) L(slacon) L(slacpy) L(sladiv) \
    L(slae2) L(slaebz) L(slaed0) L(slaed1) L(slaed2) L(slaed3) L(slaed4) L(slaed5) L(slaed6) L(slaed7) L(slaed8) L(slaed9) L(slaeda) L(slaein) L(slaev2) \
    L(slaexc) L(slag2) L(slag2d) L(slags2) L(slagtf) L(slagtm) L(slagts) L(slagv2) L(slahqr) L(slahr2) L(slahrd) L(slaic1) L(slaisnan) L(slaln2) L(slals0) L(slalsa) \
    L(slalsd) L(slamc1) L(slamc2) L(slamc4) L(slamc5) L(slamrg) L(slaneg) L(slanv2) L(slapll) L(slapmt) L(slaqgb) L(slaqge) L(slaqp2) L(slaqps) L(slaqr0) L(slaqr1) \
    L(slaqr2) L(slaqr3) L(slaqr4) L(slaqr5) L(slaqsb) L(slaqsp) L(slaqsy) L(slaqtr) L(slar2v) L(slarf) L(slarfb) L(slarfg) L(slarft) L(slarfx) L(slargv) \
    L(slarnv) L(slarra) L(slarrc) L(slarrd) L(slarrj) L(slarrk) L(slarrr) L(slartg) L(slartv) L(slaruv) L(slarz) L(slarzb) L(slarzt) L(slas2) L(slascl) \
    L(slasd0) L(slasd1) L(slasd2) L(slasd3) L(slasd4) L(slasd5) L(slasd6) L(slasd7) L(slasd8) L(slasda) L(slasdq) L(slasdt) L(slaset) L(slasq1) L(slasq2) \
    L(slasq5) L(slasq6) L(slasr) L(slasrt) L(slassq) L(slasv2) L(slaswp) L(slasy2) L(slasyf) L(slatbs) L(slatdf) L(slatps) L(slatrd) L(slatrs) L(slatrz) \
    L(slatzm) L(slauu2) L(slauum) L(sopgtr) L(sopmtr) L(sorg2l) L(sorg2r) L(sorgbr) L(sorghr) L(sorgl2) L(sorglq) L(sorgql) L(sorgqr) L(sorgr2) L(sorgrq) \
    L(sorgtr) L(sorm2l) L(sorm2r) L(sormbr) L(sormhr) L(sorml2) L(sormlq) L(sormql) L(sormqr) L(sormr2) L(sormr3) L(sormrq) L(sormrz) L(sormtr) L(spbcon) \
    L(spbequ) L(spbrfs) L(spbstf) L(spbsv) L(spbsvx) L(spbtf2) L(spbtrf) L(spbtrs) L(spocon) L(spoequ) L(sporfs) L(sposv) L(sposvx) L(spotf2) L(spotrf) \
    L(spotri) L(spotrs) L(sppcon) L(sppequ) L(spprfs) L(sppsv) L(sppsvx) L(spptrf) L(spptri) L(spptrs) L(sptcon) L(spteqr) L(sptrfs) L(sptsv) L(sptsvx) \
    L(spttrf) L(spttrs) L(sptts2) L(srot) L(srotg) L(srotm) L(srotmg) L(srscl) L(ssbev) L(ssbevd) L(ssbevx) L(ssbgst) L(ssbgv) L(ssbgvd) L(ssbgvx) \
    L(ssbmv) L(ssbtrd) L(sscal) L(sspcon) L(sspev) L(sspevd) L(sspevx) L(sspgst) L(sspgv) L(sspgvd) L(sspgvx) L(sspmv) L(sspr2) L(sspr) L(ssprfs) \
    L(sspsv) L(sspsvx) L(ssptrd) L(ssptrf) L(ssptri) L(ssptrs) L(sstebz) L(sstedc) L(sstegr) L(sstein) L(sstemr) L(ssteqr) L(ssterf) L(sstev) L(sstevd) \
    L(sstevr) L(sstevx) L(sswap) L(ssycon) L(ssyev) L(ssyevd) L(ssyevr) L(ssyevx) L(ssygs2) L(ssygst) L(ssygv) L(ssygvd) L(ssygvx) L(ssymm) L(ssymv) \
    L(ssyr2) L(ssyr2k) L(ssyr) L(ssyrfs) L(ssyrk) L(ssysv) L(ssysvx) L(ssytd2) L(ssytf2) L(ssytrd) L(ssytrf) L(ssytri) L(ssytrs) L(stbcon) L(stbmv) \
    L(stbrfs) L(stbsv) L(stbtrs) L(stgevc) L(stgex2) L(stgexc) L(stgsen) L(stgsja) L(stgsna) L(stgsy2) L(stgsyl) L(stpcon) L(stpmv) L(stprfs) L(stpsv) \
    L(stptri) L(stptrs) L(strcon) L(strevc) L(strexc) L(strmm) L(strmv) L(strrfs) L(strsen) L(strsm) L(strsna) L(strsv) L(strsyl) L(strti2) L(strtri) \
    L(strtrs) L(stzrqf) L(stzrzf) L(xerbla) L(zaxpy) L(zbdsqr) L(zcopy) L(zdotc) L(zdotu) L(zdrot) L(zdrscl) L(zdscal) L(zgbbrd) L(zgbcon) L(zgbequ) L(zgbmv) \
    L(zgbrfs) L(zgbsv) L(zgbsvx) L(zgbtf2) L(zgbtrf) L(zgbtrs) L(zgebak) L(zgebal) L(zgebd2) L(zgebrd) L(zgecon) L(zgeequ) L(zgeev) L(zgeevx) L(zgegs) \
    L(zgegv) L(zgehd2) L(zgehrd) L(zgelq2) L(zgelqf) L(zgels) L(zgelsd) L(zgelss) L(zgelsx) L(zgelsy) L(zgemm) L(zgemv) L(zgeql2) L(zgeqlf) L(zgeqp3) \
    L(zgeqpf) L(zgeqr2) L(zgeqrf) L(zgerc) L(zgerfs) L(zgerq2) L(zgerqf) L(zgeru) L(zgesc2) L(zgesdd) L(zgesv) L(zgesvd) L(zgesvx) L(zgetc2) L(zgetf2) \
    L(zgetrf) L(zgetri) L(zgetrs) L(zggbak) L(zggbal) L(zggev) L(zggevx) L(zggglm) L(zgghrd) L(zgglse) L(zggqrf) L(zggrqf) L(zggsvd) L(zggsvp) L(zgtcon) \
    L(zgtrfs) L(zgtsv) L(zgtsvx) L(zgttrf) L(zgttrs) L(zgtts2) L(zhbev) L(zhbevd) L(zhbevx) L(zhbgst) L(zhbgv) L(zhbgvd) L(zhbgvx) L(zhbmv) L(zhbtrd) \
    L(zhecon) L(zheev) L(zheevd) L(zheevr) L(zheevx) L(zhegs2) L(zhegst) L(zhegv) L(zhegvd) L(zhegvx) L(zhemm) L(zhemv) L(zher2) L(zher2k) L(zher) \
    L(zherfs) L(zherk) L(zhesv) L(zhesvx) L(zhetd2) L(zhetf2) L(zhetrd) L(zhetrf) L(zhetri) L(zhetrs) L(zhgeqz) L(zhpcon) L(zhpev) L(zhpevd) L(zhpevx) \
    L(zhpgst) L(zhpgv) L(zhpgvd) L(zhpgvx) L(zhpmv) L(zhpr2) L(zhpr) L(zhprfs) L(zhpsv) L(zhpsvx) L(zhptrd) L(zhptrf) L(zhptri) L(zhptrs) L(zhsein) \
    L(zhseqr) L(zlabrd) L(zlacgv) L(zlacn2) L(zlacon) L(zlacp2) L(zlacpy) L(zlacrm) L(zlacrt) L(zladiv) L(zlaed0) L(zlaed7) L(zlaed8) L(zlaein) L(zlaesy) \
    L(zlaev2) L(zlag2c) L(zlags2) L(zlagtm) L(zlahef) L(zlahqr) L(zlahr2) L(zlahrd) L(zlaic1) L(zlals0) L(zlalsa) L(zlalsd) L(zlapll) L(zlapmt) L(zlaqgb) \
    L(zlaqge) L(zlaqhb) L(zlaqhe) L(zlaqhp) L(zlaqp2) L(zlaqps) L(zlaqr0) L(zlaqr1) L(zlaqr2) L(zlaqr3) L(zlaqr4) L(zlaqr5) L(zlaqsb) L(zlaqsp) L(zlaqsy) \
    L(zlar2v) L(zlarcm) L(zlarf) L(zlarfb) L(zlarfg) L(zlarft) L(zlarfx) L(zlargv) L(zlarnv) L(zlartg) L(zlartv) L(zlarz) L(zlarzb) L(zlarzt) L(zlascl) \
    L(zlaset) L(zlasr) L(zlassq) L(zlaswp) L(zlasyf) L(zlatbs) L(zlatdf) L(zlatps) L(zlatrd) L(zlatrs) L(zlatrz) L(zlatzm) L(zlauu2) L(zlauum) L(zpbcon) \
    L(zpbequ) L(zpbrfs) L(zpbstf) L(zpbsv) L(zpbsvx) L(zpbtf2) L(zpbtrf) L(zpbtrs) L(zpocon) L(zpoequ) L(zporfs) L(zposv) L(zposvx) L(zpotf2) L(zpotrf) \
    L(zpotri) L(zpotrs) L(zppcon) L(zppequ) L(zpprfs) L(zppsv) L(zppsvx) L(zpptrf) L(zpptri) L(zpptrs) L(zptcon) L(zpteqr) L(zptrfs) L(zptsv) L(zptsvx) \
    L(zpttrf) L(zpttrs) L(zptts2) L(zrot) L(zrotg) L(zscal) L(zspcon) L(zspmv) L(zspr) L(zsprfs) L(zspsv) L(zspsvx) L(zsptrf) L(zsptri) L(zsptrs) \
    L(zstedc) L(zstegr) L(zstein) L(zstemr) L(zsteqr) L(zswap) L(zsycon) L(zsymm) L(zsymv) L(zsyr2k) L(zsyr) L(zsyrfs) L(zsyrk) L(zsysv) L(zsysvx) \
    L(zsytf2) L(zsytrf) L(zsytri) L(zsytrs) L(ztbcon) L(ztbmv) L(ztbrfs) L(ztbsv) L(ztbtrs) L(ztgevc) L(ztgex2) L(ztgexc) L(ztgsen) L(ztgsja) L(ztgsna) \
    L(ztgsy2) L(ztgsyl) L(ztpcon) L(ztpmv) L(ztprfs) L(ztpsv) L(ztptri) L(ztptrs) L(ztrcon) L(ztrevc) L(ztrexc) L(ztrmm) L(ztrmv) L(ztrrfs) L(ztrsen) \
    L(ztrsm) L(ztrsna) L(ztrsv) L(ztrsyl) L(ztrti2) L(ztrtri) L(ztrtrs) L(ztzrqf) L(ztzrzf) L(zung2l) L(zung2r) L(zungbr) L(zunghr) L(zungl2) L(zunglq) \
    L(zungql) L(zungqr) L(zungr2) L(zungrq) L(zungtr) L(zunm2l) L(zunm2r) L(zunmbr) L(zunmhr) L(zunml2) L(zunmlq) L(zunmql) L(zunmqr) L(zunmr2) L(zunmr3) \
    L(zunmrq) L(zunmrz) L(zunmtr) L(zupgtr) L(zupmtr)
#define LAPACK_DOUBLE(L) \
    L(clangb) L(clange) L(clangt) L(clanhb) L(clanhe) L(clanhp) L(clanhs) L(clanht) L(clansb) L(clansp) L(clansy) L(clantb) L(clantp) L(clantr) L(dasum) \
    L(dcabs1) L(ddot) L(dlamc3) L(dlamch) L(dlangb) L(dlange) L(dlangt) L(dlanhs) L(dlansb) L(dlansp) L(dlanst) L(dlansy) L(dlantb) L(dlantp) L(dlantr) L(dlapy2) \
    L(dlapy3) L(dnrm2) L(dsdot) L(dzasum) L(dznrm2) L(dzsum1) L(sasum) L(scasum) L(scnrm2) L(scsum1) L(sdot) L(sdsdot) L(slamc3) L(slamch) L(slangb) \
    L(slange) L(slangt) L(slanhs) L(slansb) L(slansp) L(slanst) L(slansy) L(slantb) L(slantp) L(slantr) L(slapy2) L(slapy3) L(snrm2) L(zlangb) L(zlange) \
    L(zlangt) L(zlanhb) L(zlanhe) L(zlanhp) L(zlanhs) L(zlanht) L(zlansb) L(zlansp) L(zlansy) L(zlantb) L(zlantp) L(zlantr)
#define LAPACK_SELECT_2(L) \
    L(cgees) L(cgeesx) L(dgees) L(dgeesx) L(sgees) L(sgeesx) L(zgees) L(zgeesx)
#define LAPACK_SELECT_3(L) \
    L(cgges) L(cggesx) L(dgges) L(dggesx) L(sgges) L(sggesx) L(zgges) L(zggesx)

#include "cpu.h"
#include "x86_interp.h"

typedef void (*RecompFn)(CPU *cpu, uint64_t max_steps);
void fn_00406460(CPU *cpu, uint64_t max_steps);
void fn_00406690(CPU *cpu, uint64_t max_steps);
void fn_004067b0(CPU *cpu, uint64_t max_steps);
void fn_004068f0(CPU *cpu, uint64_t max_steps);
void fn_00406a20(CPU *cpu, uint64_t max_steps);
void fn_00406b70(CPU *cpu, uint64_t max_steps);
void fn_0050a160(CPU *cpu, uint64_t max_steps);
void fn_0050ab10(CPU *cpu, uint64_t max_steps);
void fn_0050bf40(CPU *cpu, uint64_t max_steps);
void fn_0050c100(CPU *cpu, uint64_t max_steps);
void fn_0050d2d0(CPU *cpu, uint64_t max_steps);
void fn_0050e490(CPU *cpu, uint64_t max_steps);
void fn_005386f0(CPU *cpu, uint64_t max_steps);
void fn_00538900(CPU *cpu, uint64_t max_steps);
void fn_00538950(CPU *cpu, uint64_t max_steps);
void fn_00538990(CPU *cpu, uint64_t max_steps);
void fn_005389d0(CPU *cpu, uint64_t max_steps);
void fn_0053bb50(CPU *cpu, uint64_t max_steps);
void fn_0053cf30(CPU *cpu, uint64_t max_steps);
void fn_0053ec10(CPU *cpu, uint64_t max_steps);
void fn_0053ec50(CPU *cpu, uint64_t max_steps);
void fn_0053ef80(CPU *cpu, uint64_t max_steps);
void fn_0053f090(CPU *cpu, uint64_t max_steps);
void fn_0053fb70(CPU *cpu, uint64_t max_steps);
void fn_00541a70(CPU *cpu, uint64_t max_steps);
void fn_00541d90(CPU *cpu, uint64_t max_steps);
void fn_0056d180(CPU *cpu, uint64_t max_steps);
void fn_0056e0d0(CPU *cpu, uint64_t max_steps);
void fn_00571a90(CPU *cpu, uint64_t max_steps);
void fn_00571b70(CPU *cpu, uint64_t max_steps);
void fn_0059aed0(CPU *cpu, uint64_t max_steps);
void fn_0059bd10(CPU *cpu, uint64_t max_steps);
void fn_005ba060(CPU *cpu, uint64_t max_steps);
void fn_005bc520(CPU *cpu, uint64_t max_steps);
void fn_005bd600(CPU *cpu, uint64_t max_steps);
void fn_005bf390(CPU *cpu, uint64_t max_steps);
void fn_00619600(CPU *cpu, uint64_t max_steps);
void fn_00619b60(CPU *cpu, uint64_t max_steps);
void fn_00619c90(CPU *cpu, uint64_t max_steps);
void fn_0071d710(CPU *cpu, uint64_t max_steps);
void fn_0072f3b0(CPU *cpu, uint64_t max_steps);
void fn_0072f460(CPU *cpu, uint64_t max_steps);
void fn_0072f4c0(CPU *cpu, uint64_t max_steps);
void fn_0072f4f0(CPU *cpu, uint64_t max_steps);
void fn_0072fc70(CPU *cpu, uint64_t max_steps);
void fn_0072fd90(CPU *cpu, uint64_t max_steps);
void fn_00730830(CPU *cpu, uint64_t max_steps);
void fn_00731ad0(CPU *cpu, uint64_t max_steps);
void fn_00731b80(CPU *cpu, uint64_t max_steps);
void fn_00731f20(CPU *cpu, uint64_t max_steps);
void fn_00733a20(CPU *cpu, uint64_t max_steps);
void fn_00745500(CPU *cpu, uint64_t max_steps);
void fn_00745510(CPU *cpu, uint64_t max_steps);
void fn_00745520(CPU *cpu, uint64_t max_steps);
void fn_00745560(CPU *cpu, uint64_t max_steps);
void fn_00745a80(CPU *cpu, uint64_t max_steps);
void fn_00745af0(CPU *cpu, uint64_t max_steps);
void fn_007460a0(CPU *cpu, uint64_t max_steps);
void fn_00746190(CPU *cpu, uint64_t max_steps);
void fn_007468e0(CPU *cpu, uint64_t max_steps);
void fn_00748710(CPU *cpu, uint64_t max_steps);
void fn_0074f760(CPU *cpu, uint64_t max_steps);
void fn_007ee1d0(CPU *cpu, uint64_t max_steps);
void fn_007ee200(CPU *cpu, uint64_t max_steps);
void fn_007ee2a0(CPU *cpu, uint64_t max_steps);
void fn_007ee410(CPU *cpu, uint64_t max_steps);
void fn_007ee4b0(CPU *cpu, uint64_t max_steps);
void fn_007ee4f0(CPU *cpu, uint64_t max_steps);
void fn_007f0210(CPU *cpu, uint64_t max_steps);
void fn_007f0410(CPU *cpu, uint64_t max_steps);
void fn_007f05a0(CPU *cpu, uint64_t max_steps);
void fn_007f0910(CPU *cpu, uint64_t max_steps);
void fn_007f2a20(CPU *cpu, uint64_t max_steps);
void fn_007f2ab0(CPU *cpu, uint64_t max_steps);
void fn_007f2b90(CPU *cpu, uint64_t max_steps);
void fn_007f2c00(CPU *cpu, uint64_t max_steps);
void fn_007f2c30(CPU *cpu, uint64_t max_steps);
void fn_007f2c60(CPU *cpu, uint64_t max_steps);
void fn_007f2c90(CPU *cpu, uint64_t max_steps);
void fn_007f2cc0(CPU *cpu, uint64_t max_steps);
void fn_007f2cf0(CPU *cpu, uint64_t max_steps);
void fn_007f2d20(CPU *cpu, uint64_t max_steps);
void fn_007f2d50(CPU *cpu, uint64_t max_steps);
void fn_007f2f00(CPU *cpu, uint64_t max_steps);
void fn_007f3170(CPU *cpu, uint64_t max_steps);
void fn_007f34d0(CPU *cpu, uint64_t max_steps);
void fn_007f3500(CPU *cpu, uint64_t max_steps);
void fn_007f84f0(CPU *cpu, uint64_t max_steps);
void fn_007f8580(CPU *cpu, uint64_t max_steps);
void fn_007fb020(CPU *cpu, uint64_t max_steps);
void fn_007fb230(CPU *cpu, uint64_t max_steps);
void fn_00801970(CPU *cpu, uint64_t max_steps);
void fn_008019b0(CPU *cpu, uint64_t max_steps);
void fn_00801b70(CPU *cpu, uint64_t max_steps);
void fn_00801fd0(CPU *cpu, uint64_t max_steps);
void fn_00802ea0(CPU *cpu, uint64_t max_steps);
void fn_00804130(CPU *cpu, uint64_t max_steps);
void fn_00804140(CPU *cpu, uint64_t max_steps);
void fn_00804ef0(CPU *cpu, uint64_t max_steps);
void fn_00804f40(CPU *cpu, uint64_t max_steps);
void fn_00807c2b(CPU *cpu, uint64_t max_steps);
void fn_00807c70(CPU *cpu, uint64_t max_steps);
void fn_008082e0(CPU *cpu, uint64_t max_steps);
void fn_008084a0(CPU *cpu, uint64_t max_steps);
void fn_00808740(CPU *cpu, uint64_t max_steps);
void fn_00808820(CPU *cpu, uint64_t max_steps);
void fn_008088d0(CPU *cpu, uint64_t max_steps);
void fn_0080a240(CPU *cpu, uint64_t max_steps);
void fn_00821195(CPU *cpu, uint64_t max_steps);
void fn_0082119a(CPU *cpu, uint64_t max_steps);
void fn_008212ed(CPU *cpu, uint64_t max_steps);
void fn_008214d0(CPU *cpu, uint64_t max_steps);
void fn_00821982(CPU *cpu, uint64_t max_steps);
void fn_008219dd(CPU *cpu, uint64_t max_steps);
void fn_00821c3e(CPU *cpu, uint64_t max_steps);
void fn_00821ce6(CPU *cpu, uint64_t max_steps);
void fn_00821d18(CPU *cpu, uint64_t max_steps);
void fn_00821d1e(CPU *cpu, uint64_t max_steps);
void fn_00821f40(CPU *cpu, uint64_t max_steps);
void fn_00822070(CPU *cpu, uint64_t max_steps);
void fn_00822d5d(CPU *cpu, uint64_t max_steps);
void fn_00822da8(CPU *cpu, uint64_t max_steps);
void fn_00822de5(CPU *cpu, uint64_t max_steps);
void fn_0082327c(CPU *cpu, uint64_t max_steps);
void fn_008232ce(CPU *cpu, uint64_t max_steps);
void fn_008232d8(CPU *cpu, uint64_t max_steps);
void fn_00823438(CPU *cpu, uint64_t max_steps);
void fn_00823521(CPU *cpu, uint64_t max_steps);
void fn_00823563(CPU *cpu, uint64_t max_steps);
void fn_008236c0(CPU *cpu, uint64_t max_steps);
void fn_0082374f(CPU *cpu, uint64_t max_steps);
void fn_0082378e(CPU *cpu, uint64_t max_steps);
void fn_00823945(CPU *cpu, uint64_t max_steps);
void fn_00823a0e(CPU *cpu, uint64_t max_steps);
void fn_00823afe(CPU *cpu, uint64_t max_steps);
void fn_00823b2e(CPU *cpu, uint64_t max_steps);
void fn_00823b37(CPU *cpu, uint64_t max_steps);
void fn_00823b76(CPU *cpu, uint64_t max_steps);
void fn_00823bdb(CPU *cpu, uint64_t max_steps);
void fn_00823cae(CPU *cpu, uint64_t max_steps);
void fn_00823cd0(CPU *cpu, uint64_t max_steps);
void fn_00823d26(CPU *cpu, uint64_t max_steps);
void fn_00823fa2(CPU *cpu, uint64_t max_steps);
void fn_00823fd1(CPU *cpu, uint64_t max_steps);
void fn_00823ff4(CPU *cpu, uint64_t max_steps);
void fn_00824023(CPU *cpu, uint64_t max_steps);
void fn_0082413f(CPU *cpu, uint64_t max_steps);
void fn_00824192(CPU *cpu, uint64_t max_steps);
void fn_008241b0(CPU *cpu, uint64_t max_steps);
void fn_00824222(CPU *cpu, uint64_t max_steps);
void fn_0082422b(CPU *cpu, uint64_t max_steps);
void fn_00824257(CPU *cpu, uint64_t max_steps);
void fn_00824269(CPU *cpu, uint64_t max_steps);
void fn_008243d1(CPU *cpu, uint64_t max_steps);
void fn_00824416(CPU *cpu, uint64_t max_steps);
void fn_008244c0(CPU *cpu, uint64_t max_steps);
void fn_008244d1(CPU *cpu, uint64_t max_steps);
void fn_008244f6(CPU *cpu, uint64_t max_steps);
void fn_00824570(CPU *cpu, uint64_t max_steps);
void fn_00825183(CPU *cpu, uint64_t max_steps);
void fn_0082524d(CPU *cpu, uint64_t max_steps);
void fn_00825456(CPU *cpu, uint64_t max_steps);
void fn_00825488(CPU *cpu, uint64_t max_steps);
void fn_008260ff(CPU *cpu, uint64_t max_steps);
void fn_00826330(CPU *cpu, uint64_t max_steps);
void fn_00826590(CPU *cpu, uint64_t max_steps);
void fn_008265a0(CPU *cpu, uint64_t max_steps);
void fn_008266f0(CPU *cpu, uint64_t max_steps);
void fn_00826a57(CPU *cpu, uint64_t max_steps);
void fn_00827b0c(CPU *cpu, uint64_t max_steps);
void fn_00827b3d(CPU *cpu, uint64_t max_steps);
void fn_00827d25(CPU *cpu, uint64_t max_steps);
void fn_00827dec(CPU *cpu, uint64_t max_steps);
void fn_00827e74(CPU *cpu, uint64_t max_steps);
void fn_00827e9e(CPU *cpu, uint64_t max_steps);
void fn_00827f4b(CPU *cpu, uint64_t max_steps);
void fn_008286e0(CPU *cpu, uint64_t max_steps);
void fn_0082871b(CPU *cpu, uint64_t max_steps);
void fn_00828b31(CPU *cpu, uint64_t max_steps);
void fn_00828c4a(CPU *cpu, uint64_t max_steps);
void fn_00828cb7(CPU *cpu, uint64_t max_steps);
void fn_0082aad4(CPU *cpu, uint64_t max_steps);
void fn_0082aae2(CPU *cpu, uint64_t max_steps);
void fn_0082ac74(CPU *cpu, uint64_t max_steps);
void fn_0082acbd(CPU *cpu, uint64_t max_steps);
void fn_0082ad12(CPU *cpu, uint64_t max_steps);
void fn_0082ad3f(CPU *cpu, uint64_t max_steps);
void fn_0082adbe(CPU *cpu, uint64_t max_steps);
void fn_0082af38(CPU *cpu, uint64_t max_steps);
void fn_0082b019(CPU *cpu, uint64_t max_steps);
void fn_0082b181(CPU *cpu, uint64_t max_steps);
void fn_0082b18a(CPU *cpu, uint64_t max_steps);
void fn_0082b193(CPU *cpu, uint64_t max_steps);
void fn_0082b206(CPU *cpu, uint64_t max_steps);
void fn_0082b31f(CPU *cpu, uint64_t max_steps);
void fn_0082b44a(CPU *cpu, uint64_t max_steps);
void fn_0082b617(CPU *cpu, uint64_t max_steps);
void fn_0082b69e(CPU *cpu, uint64_t max_steps);
void fn_0082b6c2(CPU *cpu, uint64_t max_steps);
void fn_0082b867(CPU *cpu, uint64_t max_steps);
void fn_0082b8ee(CPU *cpu, uint64_t max_steps);
void fn_0082b912(CPU *cpu, uint64_t max_steps);
void fn_0082b986(CPU *cpu, uint64_t max_steps);
void fn_0082ba0d(CPU *cpu, uint64_t max_steps);
void fn_0082bb1e(CPU *cpu, uint64_t max_steps);
void fn_0082beda(CPU *cpu, uint64_t max_steps);
void fn_0082c0b9(CPU *cpu, uint64_t max_steps);
void fn_0082c457(CPU *cpu, uint64_t max_steps);
void fn_0082c471(CPU *cpu, uint64_t max_steps);
void fn_0082c556(CPU *cpu, uint64_t max_steps);
void fn_0082c59e(CPU *cpu, uint64_t max_steps);
void fn_0082c5c9(CPU *cpu, uint64_t max_steps);
void fn_0082c8e1(CPU *cpu, uint64_t max_steps);
void fn_0082c998(CPU *cpu, uint64_t max_steps);
void fn_0082ca9e(CPU *cpu, uint64_t max_steps);
void fn_0082d1c2(CPU *cpu, uint64_t max_steps);
void fn_0082d4c0(CPU *cpu, uint64_t max_steps);
void fn_0082d520(CPU *cpu, uint64_t max_steps);
void fn_0082d6c1(CPU *cpu, uint64_t max_steps);
void fn_0082d726(CPU *cpu, uint64_t max_steps);
void fn_0082d88a(CPU *cpu, uint64_t max_steps);
void fn_0082d8f3(CPU *cpu, uint64_t max_steps);
void fn_0082d9ba(CPU *cpu, uint64_t max_steps);
void fn_0082db26(CPU *cpu, uint64_t max_steps);
void fn_0082dbc8(CPU *cpu, uint64_t max_steps);
void fn_0082fbe7(CPU *cpu, uint64_t max_steps);
void fn_0082fe09(CPU *cpu, uint64_t max_steps);
void fn_00830068(CPU *cpu, uint64_t max_steps);
void fn_00830fb8(CPU *cpu, uint64_t max_steps);
void fn_00832f45(CPU *cpu, uint64_t max_steps);
void fn_00832f74(CPU *cpu, uint64_t max_steps);
void fn_00832f9d(CPU *cpu, uint64_t max_steps);
void fn_0083319e(CPU *cpu, uint64_t max_steps);
void fn_00833344(CPU *cpu, uint64_t max_steps);
void fn_0083348b(CPU *cpu, uint64_t max_steps);
void fn_00833494(CPU *cpu, uint64_t max_steps);
void fn_008334b2(CPU *cpu, uint64_t max_steps);
void fn_0083361b(CPU *cpu, uint64_t max_steps);
void fn_00833ba6(CPU *cpu, uint64_t max_steps);
void fn_00833c31(CPU *cpu, uint64_t max_steps);
void fn_00833d2c(CPU *cpu, uint64_t max_steps);
void fn_00833d6d(CPU *cpu, uint64_t max_steps);
void fn_00833de0(CPU *cpu, uint64_t max_steps);
void fn_00833e02(CPU *cpu, uint64_t max_steps);
void fn_00833ff8(CPU *cpu, uint64_t max_steps);
void fn_00834334(CPU *cpu, uint64_t max_steps);
void fn_00834379(CPU *cpu, uint64_t max_steps);
void fn_00834389(CPU *cpu, uint64_t max_steps);
void fn_00835177(CPU *cpu, uint64_t max_steps);
void fn_00835270(CPU *cpu, uint64_t max_steps);
void fn_00835335(CPU *cpu, uint64_t max_steps);
void fn_00836d6c(CPU *cpu, uint64_t max_steps);
void fn_00836da3(CPU *cpu, uint64_t max_steps);
void fn_00836e91(CPU *cpu, uint64_t max_steps);
void fn_00836ece(CPU *cpu, uint64_t max_steps);

typedef struct { uint32_t va; RecompFn fn; } FnEntry;
static const FnEntry kFnTable[] = {
    { 0x00406460u, fn_00406460 },
    { 0x00406690u, fn_00406690 },
    { 0x004067b0u, fn_004067b0 },
    { 0x004068f0u, fn_004068f0 },
    { 0x00406a20u, fn_00406a20 },
    { 0x00406b70u, fn_00406b70 },
    { 0x0050a160u, fn_0050a160 },
    { 0x0050ab10u, fn_0050ab10 },
    { 0x0050bf40u, fn_0050bf40 },
    { 0x0050c100u, fn_0050c100 },
    { 0x0050d2d0u, fn_0050d2d0 },
    { 0x0050e490u, fn_0050e490 },
    { 0x005386f0u, fn_005386f0 },
    { 0x00538900u, fn_00538900 },
    { 0x00538950u, fn_00538950 },
    { 0x00538990u, fn_00538990 },
    { 0x005389d0u, fn_005389d0 },
    { 0x0053bb50u, fn_0053bb50 },
    { 0x0053cf30u, fn_0053cf30 },
    { 0x0053ec10u, fn_0053ec10 },
    { 0x0053ec50u, fn_0053ec50 },
    { 0x0053ef80u, fn_0053ef80 },
    { 0x0053f090u, fn_0053f090 },
    { 0x0053fb70u, fn_0053fb70 },
    { 0x00541a70u, fn_00541a70 },
    { 0x00541d90u, fn_00541d90 },
    { 0x0056d180u, fn_0056d180 },
    { 0x0056e0d0u, fn_0056e0d0 },
    { 0x00571a90u, fn_00571a90 },
    { 0x00571b70u, fn_00571b70 },
    { 0x0059aed0u, fn_0059aed0 },
    { 0x0059bd10u, fn_0059bd10 },
    { 0x005ba060u, fn_005ba060 },
    { 0x005bc520u, fn_005bc520 },
    { 0x005bd600u, fn_005bd600 },
    { 0x005bf390u, fn_005bf390 },
    { 0x00619600u, fn_00619600 },
    { 0x00619b60u, fn_00619b60 },
    { 0x00619c90u, fn_00619c90 },
    { 0x0071d710u, fn_0071d710 },
    { 0x0072f3b0u, fn_0072f3b0 },
    { 0x0072f460u, fn_0072f460 },
    { 0x0072f4c0u, fn_0072f4c0 },
    { 0x0072f4f0u, fn_0072f4f0 },
    { 0x0072fc70u, fn_0072fc70 },
    { 0x0072fd90u, fn_0072fd90 },
    { 0x00730830u, fn_00730830 },
    { 0x00731ad0u, fn_00731ad0 },
    { 0x00731b80u, fn_00731b80 },
    { 0x00731f20u, fn_00731f20 },
    { 0x00733a20u, fn_00733a20 },
    { 0x00745500u, fn_00745500 },
    { 0x00745510u, fn_00745510 },
    { 0x00745520u, fn_00745520 },
    { 0x00745560u, fn_00745560 },
    { 0x00745a80u, fn_00745a80 },
    { 0x00745af0u, fn_00745af0 },
    { 0x007460a0u, fn_007460a0 },
    { 0x00746190u, fn_00746190 },
    { 0x007468e0u, fn_007468e0 },
    { 0x00748710u, fn_00748710 },
    { 0x0074f760u, fn_0074f760 },
    { 0x007ee1d0u, fn_007ee1d0 },
    { 0x007ee200u, fn_007ee200 },
    { 0x007ee2a0u, fn_007ee2a0 },
    { 0x007ee410u, fn_007ee410 },
    { 0x007ee4b0u, fn_007ee4b0 },
    { 0x007ee4f0u, fn_007ee4f0 },
    { 0x007f0210u, fn_007f0210 },
    { 0x007f0410u, fn_007f0410 },
    { 0x007f05a0u, fn_007f05a0 },
    { 0x007f0910u, fn_007f0910 },
    { 0x007f2a20u, fn_007f2a20 },
    { 0x007f2ab0u, fn_007f2ab0 },
    { 0x007f2b90u, fn_007f2b90 },
    { 0x007f2c00u, fn_007f2c00 },
    { 0x007f2c30u, fn_007f2c30 },
    { 0x007f2c60u, fn_007f2c60 },
    { 0x007f2c90u, fn_007f2c90 },
    { 0x007f2cc0u, fn_007f2cc0 },
    { 0x007f2cf0u, fn_007f2cf0 },
    { 0x007f2d20u, fn_007f2d20 },
    { 0x007f2d50u, fn_007f2d50 },
    { 0x007f2f00u, fn_007f2f00 },
    { 0x007f3170u, fn_007f3170 },
    { 0x007f34d0u, fn_007f34d0 },
    { 0x007f3500u, fn_007f3500 },
    { 0x007f84f0u, fn_007f84f0 },
    { 0x007f8580u, fn_007f8580 },
    { 0x007fb020u, fn_007fb020 },
    { 0x007fb230u, fn_007fb230 },
    { 0x00801970u, fn_00801970 },
    { 0x008019b0u, fn_008019b0 },
    { 0x00801b70u, fn_00801b70 },
    { 0x00801fd0u, fn_00801fd0 },
    { 0x00802ea0u, fn_00802ea0 },
    { 0x00804130u, fn_00804130 },
    { 0x00804140u, fn_00804140 },
    { 0x00804ef0u, fn_00804ef0 },
    { 0x00804f40u, fn_00804f40 },
    { 0x00807c2bu, fn_00807c2b },
    { 0x00807c70u, fn_00807c70 },
    { 0x008082e0u, fn_008082e0 },
    { 0x008084a0u, fn_008084a0 },
    { 0x00808740u, fn_00808740 },
    { 0x00808820u, fn_00808820 },
    { 0x008088d0u, fn_008088d0 },
    { 0x0080a240u, fn_0080a240 },
    { 0x00821195u, fn_00821195 },
    { 0x0082119au, fn_0082119a },
    { 0x008212edu, fn_008212ed },
    { 0x008214d0u, fn_008214d0 },
    { 0x00821982u, fn_00821982 },
    { 0x008219ddu, fn_008219dd },
    { 0x00821c3eu, fn_00821c3e },
    { 0x00821ce6u, fn_00821ce6 },
    { 0x00821d18u, fn_00821d18 },
    { 0x00821d1eu, fn_00821d1e },
    { 0x00821f40u, fn_00821f40 },
    { 0x00822070u, fn_00822070 },
    { 0x00822d5du, fn_00822d5d },
    { 0x00822da8u, fn_00822da8 },
    { 0x00822de5u, fn_00822de5 },
    { 0x0082327cu, fn_0082327c },
    { 0x008232ceu, fn_008232ce },
    { 0x008232d8u, fn_008232d8 },
    { 0x00823438u, fn_00823438 },
    { 0x00823521u, fn_00823521 },
    { 0x00823563u, fn_00823563 },
    { 0x008236c0u, fn_008236c0 },
    { 0x0082374fu, fn_0082374f },
    { 0x0082378eu, fn_0082378e },
    { 0x00823945u, fn_00823945 },
    { 0x00823a0eu, fn_00823a0e },
    { 0x00823afeu, fn_00823afe },
    { 0x00823b2eu, fn_00823b2e },
    { 0x00823b37u, fn_00823b37 },
    { 0x00823b76u, fn_00823b76 },
    { 0x00823bdbu, fn_00823bdb },
    { 0x00823caeu, fn_00823cae },
    { 0x00823cd0u, fn_00823cd0 },
    { 0x00823d26u, fn_00823d26 },
    { 0x00823fa2u, fn_00823fa2 },
    { 0x00823fd1u, fn_00823fd1 },
    { 0x00823ff4u, fn_00823ff4 },
    { 0x00824023u, fn_00824023 },
    { 0x0082413fu, fn_0082413f },
    { 0x00824192u, fn_00824192 },
    { 0x008241b0u, fn_008241b0 },
    { 0x00824222u, fn_00824222 },
    { 0x0082422bu, fn_0082422b },
    { 0x00824257u, fn_00824257 },
    { 0x00824269u, fn_00824269 },
    { 0x008243d1u, fn_008243d1 },
    { 0x00824416u, fn_00824416 },
    { 0x008244c0u, fn_008244c0 },
    { 0x008244d1u, fn_008244d1 },
    { 0x008244f6u, fn_008244f6 },
    { 0x00824570u, fn_00824570 },
    { 0x00825183u, fn_00825183 },
    { 0x0082524du, fn_0082524d },
    { 0x00825456u, fn_00825456 },
    { 0x00825488u, fn_00825488 },
    { 0x008260ffu, fn_008260ff },
    { 0x00826330u, fn_00826330 },
    { 0x00826590u, fn_00826590 },
    { 0x008265a0u, fn_008265a0 },
    { 0x008266f0u, fn_008266f0 },
    { 0x00826a57u, fn_00826a57 },
    { 0x00827b0cu, fn_00827b0c },
    { 0x00827b3du, fn_00827b3d },
    { 0x00827d25u, fn_00827d25 },
    { 0x00827decu, fn_00827dec },
    { 0x00827e74u, fn_00827e74 },
    { 0x00827e9eu, fn_00827e9e },
    { 0x00827f4bu, fn_00827f4b },
    { 0x008286e0u, fn_008286e0 },
    { 0x0082871bu, fn_0082871b },
    { 0x00828b31u, fn_00828b31 },
    { 0x00828c4au, fn_00828c4a },
    { 0x00828cb7u, fn_00828cb7 },
    { 0x0082aad4u, fn_0082aad4 },
    { 0x0082aae2u, fn_0082aae2 },
    { 0x0082ac74u, fn_0082ac74 },
    { 0x0082acbdu, fn_0082acbd },
    { 0x0082ad12u, fn_0082ad12 },
    { 0x0082ad3fu, fn_0082ad3f },
    { 0x0082adbeu, fn_0082adbe },
    { 0x0082af38u, fn_0082af38 },
    { 0x0082b019u, fn_0082b019 },
    { 0x0082b181u, fn_0082b181 },
    { 0x0082b18au, fn_0082b18a },
    { 0x0082b193u, fn_0082b193 },
    { 0x0082b206u, fn_0082b206 },
    { 0x0082b31fu, fn_0082b31f },
    { 0x0082b44au, fn_0082b44a },
    { 0x0082b617u, fn_0082b617 },
    { 0x0082b69eu, fn_0082b69e },
    { 0x0082b6c2u, fn_0082b6c2 },
    { 0x0082b867u, fn_0082b867 },
    { 0x0082b8eeu, fn_0082b8ee },
    { 0x0082b912u, fn_0082b912 },
    { 0x0082b986u, fn_0082b986 },
    { 0x0082ba0du, fn_0082ba0d },
    { 0x0082bb1eu, fn_0082bb1e },
    { 0x0082bedau, fn_0082beda },
    { 0x0082c0b9u, fn_0082c0b9 },
    { 0x0082c457u, fn_0082c457 },
    { 0x0082c471u, fn_0082c471 },
    { 0x0082c556u, fn_0082c556 },
    { 0x0082c59eu, fn_0082c59e },
    { 0x0082c5c9u, fn_0082c5c9 },
    { 0x0082c8e1u, fn_0082c8e1 },
    { 0x0082c998u, fn_0082c998 },
    { 0x0082ca9eu, fn_0082ca9e },
    { 0x0082d1c2u, fn_0082d1c2 },
    { 0x0082d4c0u, fn_0082d4c0 },
    { 0x0082d520u, fn_0082d520 },
    { 0x0082d6c1u, fn_0082d6c1 },
    { 0x0082d726u, fn_0082d726 },
    { 0x0082d88au, fn_0082d88a },
    { 0x0082d8f3u, fn_0082d8f3 },
    { 0x0082d9bau, fn_0082d9ba },
    { 0x0082db26u, fn_0082db26 },
    { 0x0082dbc8u, fn_0082dbc8 },
    { 0x0082fbe7u, fn_0082fbe7 },
    { 0x0082fe09u, fn_0082fe09 },
    { 0x00830068u, fn_00830068 },
    { 0x00830fb8u, fn_00830fb8 },
    { 0x00832f45u, fn_00832f45 },
    { 0x00832f74u, fn_00832f74 },
    { 0x00832f9du, fn_00832f9d },
    { 0x0083319eu, fn_0083319e },
    { 0x00833344u, fn_00833344 },
    { 0x0083348bu, fn_0083348b },
    { 0x00833494u, fn_00833494 },
    { 0x008334b2u, fn_008334b2 },
    { 0x0083361bu, fn_0083361b },
    { 0x00833ba6u, fn_00833ba6 },
    { 0x00833c31u, fn_00833c31 },
    { 0x00833d2cu, fn_00833d2c },
    { 0x00833d6du, fn_00833d6d },
    { 0x00833de0u, fn_00833de0 },
    { 0x00833e02u, fn_00833e02 },
    { 0x00833ff8u, fn_00833ff8 },
    { 0x00834334u, fn_00834334 },
    { 0x00834379u, fn_00834379 },
    { 0x00834389u, fn_00834389 },
    { 0x00835177u, fn_00835177 },
    { 0x00835270u, fn_00835270 },
    { 0x00835335u, fn_00835335 },
    { 0x00836d6cu, fn_00836d6c },
    { 0x00836da3u, fn_00836da3 },
    { 0x00836e91u, fn_00836e91 },
    { 0x00836eceu, fn_00836ece },
};
static const int kFnCount = 255;

RecompFn recomp_lookup(uint32_t va) {
    int lo = 0, hi = kFnCount - 1;
    while (lo <= hi) {
        int mid = (lo + hi) >> 1;
        uint32_t mva = kFnTable[mid].va;
        if (mva == va) return kFnTable[mid].fn;
        if (mva < va) lo = mid + 1; else hi = mid - 1;
    }
    return NULL;
}

int recomp_run_hybrid(CPU *cpu, uint64_t max_steps) {
    while (!cpu->halted && cpu->insn_count < max_steps) {
        RecompFn fn = recomp_lookup(cpu->eip);
        if (fn) { fn(cpu, max_steps); }
        else { if (x86_step(cpu) <= 0) return -1; }
    }
    return 0;
}

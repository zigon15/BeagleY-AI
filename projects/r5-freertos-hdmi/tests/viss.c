#include <assert.h>
#include <stdio.h>
#include "viss_path.h"

/* Exercise the same SDK initialization and format transitions as the MCU.
 * The SDK's default 4x4 timing must never survive a 2x2 DPC request. */
int main(void)
{
    Vhwa_M2mVissParams p = {0};
    Vhwa_m2mVissParamsInit(&p);
    const unsigned bypass = p.cfa_mode;
    Rfe_DpcOtfConfig dpc;
    CameraSettings s = cameraDefaults(false);
    vissPath(&p,&dpc,&s);
    assert(!p.enableDpc && !dpc.enable && !p.enableNsf4 && p.cfa_mode == bypass);
    assert(cameraSetting(&s,SET_DPC,1));
    vissPath(&p,&dpc,&s);
    assert(p.enableDpc && !p.enableNsf4 && dpc.enable);
    assert(p.cfa_mode == RFE_CFA_CFG_MODE_2_LEGACY && p.cfa_mode == dpc.cfa_mode);
    assert(dpc.cfa_phase == 0 && dpc.threshold[0] == 25 && dpc.thrx[7] == 32768);
    assert(cameraSetting(&s,SET_NOISE,NOISE_AUTO));
    vissPath(&p,&dpc,&s);
    assert(p.enableNsf4 && dpc.enable && p.cfa_mode == dpc.cfa_mode);
    assert(cameraSetting(&s,SET_DPC,0));
    vissPath(&p,&dpc,&s);
    assert(!p.enableDpc && !dpc.enable && p.cfa_mode == bypass && p.enableNsf4);
    s = cameraDefaults(true);
    vissPath(&p,&dpc,&s);
    assert(!p.enableNsf4 && !p.enableDpc && !dpc.enable && p.cfa_mode == bypass);
    puts("@INFO VPAC3L VISS and RAWFE Bayer timing, independent filter toggles and bypass passed\r");
}

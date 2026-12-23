/* Feed the PC test bench the same detection threshold used on the C75. */
#include <stdio.h>
#include <assert.h>
#include "detection_layer.h"

int main(int argc, char **argv)
{
    assert(argc == 3);
    FILE *fp = fopen(argv[1],"rb");
    assert(fp && !fseek(fp,0,SEEK_END));
    long size = ftell(fp);
    assert(size > 0 && !fseek(fp,0,SEEK_SET));
    sTIDL_Network_t *net = malloc(size);
    assert(net && fread(net,size,1,fp) && !fclose(fp));
    assert(net->netVersion == TIDL_NET_VERSION_FW_ACTIVE && configureDetections(net));
    fp = fopen(argv[2],"wb");
    assert(fp && fwrite(net,size,1,fp) && !fclose(fp));
    free(net);
}

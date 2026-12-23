/* Build the fixed YOLOX benchmark input from TI's sample JPEG. */
#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_JPEG
#define STBI_NO_LINEAR
#define STBI_NO_SIMD
#include <stb_image.h>

int main(int argc, char **argv)
{
    int w, h, channels;
    if (argc != 3) return 1;
    unsigned char *rgb = stbi_load(argv[1],&w,&h,&channels,3);
    if (!rgb || w != 640 || h != 425) return 1;
    /* Center crop to the live camera's aspect ratio, then corner-pad BGR. */
    static unsigned char input[3][416][416];
    memset(input,114,sizeof(input));
    for (int y = 0; y < 234; ++y)
        for (int x = 0; x < 416; ++x) {
            int sy = (h-360)/2+(2*y+1)*360/468;
            int sx = (2*x+1)*w/832;
            for (int c = 0; c < 3; ++c)
                input[c][y][x] = rgb[3*(sy*w+sx)+2-c];
        }
    stbi_image_free(rgb);
    FILE *output = fopen(argv[2],"wb");
    return !output || fwrite(input,sizeof(input),1,output) != 1 || fclose(output);
}

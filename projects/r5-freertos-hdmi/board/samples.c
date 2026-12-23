/* Deterministic planar benchmark inputs. Use the same decoder on every host. */
#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_JPEG
#define STBI_ONLY_PNG
#define STBI_NO_LINEAR
#define STBI_NO_SIMD
#include <stb_image.h>

int main(int argc, char **argv)
{
    if (argc != 6) return 1;
    int w, h, channels, width = atoi(argv[3]), height = atoi(argv[4]);
    unsigned char *rgb = stbi_load(argv[1],&w,&h,&channels,3);
    if (!rgb || width <= 0 || height <= 0) return 1;
    int depth = !strcmp(argv[5],"depth"), crop = !strcmp(argv[5],"classify");
    int dw = width, dh = height;
    if (crop) {
        dw = w < h ? 256 : 256*w/h;
        dh = w < h ? 256*h/w : 256;
    } else if (!depth) {
        if (w*height > h*width) dh = h*width/w;
        else dw = w*height/h;
    }
    FILE *out = fopen(argv[2],"wb");
    if (!out || !dw || !dh) return 1;
    for (int c = 0; c < 3; ++c)
        for (int y = 0; y < height; ++y)
            for (int x = 0; x < width; ++x) {
                int sy = (2*y+1+(crop ? dh-height : 0))*h/(2*dh);
                int sx = (2*x+1+(crop ? dw-width : 0))*w/(2*dw);
                unsigned char b = x >= dw || y >= dh ? 114 : rgb[3*(sy*w+sx)+(depth ? c : 2-c)];
                if (width == 640 || depth) {
                    float v = depth ? b/255.0f : b;
                    if (fwrite(&v,sizeof(v),1,out) != 1) return 1;
                } else if (fputc(b,out) == EOF) return 1;
            }
    stbi_image_free(rgb);
    return fclose(out) != 0;
}

/* Rasterize the SDK's Lato Regular on the host. Only 8-bit coverage and
 * glyph metrics are linked into the renderer; no font parser on the MCU. */
#include <stdio.h>
#include <stdlib.h>
#define STB_TRUETYPE_IMPLEMENTATION
#include <stb_truetype.h>

int main(int argc, char **argv)
{
    static unsigned char ttf[1024 * 1024];
    const int heights[] = {14, 18, 22, 26, 32, 40, 52};
    FILE *file = argc == 3 ? fopen(argv[1], "rb") : NULL;
    if (!file || !fread(ttf, 1, sizeof(ttf), file) || !feof(file))
        return 1;
    fclose(file);
    stbtt_fontinfo font;
    if (!stbtt_InitFont(&font, ttf, 0))
        return 1;
    FILE *metrics = fopen(argv[2], "w");
    if (!metrics)
        return 1;
    fprintf(metrics, "static const unsigned char height[FONT_COUNT] = {");
    for (unsigned i = 0; i < sizeof(heights)/sizeof(*heights); ++i)
        fprintf(metrics, "%d,", heights[i]);
    fprintf(metrics, "};\nstatic const unsigned char advance[FONT_COUNT][95] = {\n");
    puts("static const struct Glyph { int x,y,w,h,advance; unsigned offset; } glyph[FONT_COUNT][95] = {");
    static unsigned char atlas[512 * 1024];
    unsigned used = 0;
    for (unsigned i = 0; i < sizeof(heights)/sizeof(*heights); ++i) {
        float scale = stbtt_ScaleForPixelHeight(&font, heights[i]);
        puts("{");
        fprintf(metrics, "{");
        for (int c = 32; c <= 126; ++c) {
            int w, h, x, y, advance;
            stbtt_GetCodepointHMetrics(&font, c, &advance, NULL);
            unsigned char *bitmap = stbtt_GetCodepointBitmap(&font, scale, scale, c, &w, &h, &x, &y);
            if (used + w*h > sizeof(atlas) || (w*h != 0 && !bitmap))
                return 1;
            printf("{%d,%d,%d,%d,%d,%u},\n", x,y,w,h,(int)(advance*scale+0.5f),used);
            fprintf(metrics, "%d,", (int)(advance*scale+0.5f));
            for (int j = 0; j < w*h; ++j)
                atlas[used++] = bitmap[j];
            stbtt_FreeBitmap(bitmap, NULL);
        }
        puts("},");
        fprintf(metrics, "},\n");
    }
    puts("};\nstatic const unsigned char coverage[] = {");
    for (unsigned i = 0; i < used; ++i)
        printf("%u,%s", atlas[i], (i % 32 == 31) ? "\n" : "");
    puts("};");
    fprintf(metrics, "};\n");
    return ferror(stdout) || fclose(metrics) ? 1 : 0;
}

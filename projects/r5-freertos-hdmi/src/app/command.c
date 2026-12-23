#include <string.h>
#include "command.h"
#include "camera_controls.h"
#include "vision.h"

const char *dpcName(unsigned mode)
{
    static const char *const names[] = {
        [DPC_OFF]="off", [DPC_HIGH]="high", [DPC_MEDIUM]="medium", [DPC_LOW]="low", [DPC_AUTO]="auto"
    };
    return mode < sizeof(names)/sizeof(*names) ? names[mode] : "unknown";
}

static bool number(const char **p, unsigned min, unsigned max, unsigned *out)
{
    const char *s = *p;
    unsigned value = 0;
    while (*s >= '0' && *s <= '9') {
        value = value*10+(*s++-'0');
        if (value > max) return false;
    }
    if (s == *p || value < min) return false;
    *p = s;
    *out = value;
    return true;
}

static enum Input setting(CommandLine *line, const char *s)
{
    static const struct {
        const char *key;
        enum Input cmd;
        unsigned min, max;
    } options[] = {
        {"exposure ",CAM_EXPOSURE,EXPOSURE_MIN,EXPOSURE_MAX},
        {"gain ",CAM_GAIN,1,GAIN_MAX},
        {"saturation ",CAM_SATURATION,0,SATURATION_MAX},
        {"contrast ",CAM_CONTRAST,CONTRAST_MIN,CONTRAST_MAX},
        {"gamma ",CAM_GAMMA,GAMMA_MIN,GAMMA_MAX}
    };
    line->value = 0;
    if (!strcmp(s,"auto fast") || !strcmp(s,"auto normal")) {
        line->value = s[5] == 'f' ? RESPONSE_FAST : RESPONSE_NORMAL;
        return CAM_RESPONSE;
    }
    if (!strncmp(s,"noise ",6)) {
        s += 6;
        if (!strcmp(s,"off")) line->value = NOISE_OFF;
        else if (!strcmp(s,"auto")) line->value = NOISE_AUTO;
        else if (!strcmp(s,"low")) line->value = NOISE_LOW;
        else if (!strcmp(s,"medium")) line->value = NOISE_MEDIUM;
        else if (!strcmp(s,"high")) line->value = NOISE_HIGH;
        else return UNKNOWN;
        return CAM_NOISE;
    }
    if (!strncmp(s,"dpc ",4)) {
        s += 4;
        if (!strcmp(s,"on")) s = "high";
        for (unsigned mode = DPC_OFF; mode <= DPC_AUTO; ++mode) {
            if (!strcmp(s,dpcName(mode))) {
                line->value = mode;
                return CAM_DPC;
            }
        }
        return UNKNOWN;
    }
    if (!strncmp(s,"auto ",5) || !strncmp(s,"ccm ",4)) {
        bool all = s[0] == 'a';
        enum Input cmd = all ? CAM_AUTO : CAM_CCM;
        s += all ? 5 : 4;
        if (!strcmp(s,"on")) line->value = 1;
        else if (strcmp(s,"off")) return UNKNOWN;
        return cmd;
    }
    if (!strcmp(s,"meter h3a") || !strcmp(s,"meter raw")) {
        line->value = s[6] == 'h';
        return CAM_METER;
    }
    if (!strncmp(s,"wb ",3)) {
        unsigned r,g,b;
        s += 3;
        if (!strcmp(s,"auto")) return CAM_WB;
        if (!number(&s,WB_MIN,WB_MAX,&r) || *s++ != ' ' ||
            !number(&s,WB_MIN,WB_MAX,&g) || *s++ != ' ' ||
            !number(&s,WB_MIN,WB_MAX,&b) || *s) return UNKNOWN;
        line->value = packWhite(r,g,b);
        return CAM_WB;
    }
    for (unsigned i = 0; i < sizeof(options)/sizeof(*options); ++i) {
        size_t n = strlen(options[i].key);
        if (strncmp(s,options[i].key,n)) continue;
        s += n;
        enum Input cmd = options[i].cmd;
        if ((cmd == CAM_EXPOSURE || cmd == CAM_GAIN) && !strcmp(s,"auto")) return cmd;
        return number(&s,options[i].min,options[i].max,&line->value) && !*s ? cmd : UNKNOWN;
    }
    return UNKNOWN;
}

static enum Input parse(CommandLine *line)
{
    char *s = line->bytes;
    while (*s == ' ') ++s;
    size_t n = strlen(s);
    while (n && s[n-1] == ' ') s[--n] = '\0';
    if (!n) return EMPTY;
    for (size_t i = 0; i < n; ++i)
        if (s[i] >= 'A' && s[i] <= 'Z') s[i] += 'a'-'A';
    if (!line->count || strcmp(line->history[(line->next+HISTORY-1)%HISTORY],s)) {
        strcpy(line->history[line->next],s);
        line->next = (line->next+1)%HISTORY;
        if (line->count < HISTORY) ++line->count;
    }
    if (!strcmp(s,"help") || !strcmp(s,"?")) return HELP;
    if (!strcmp(s,"status") || !strcmp(s,"gfx status") || !strcmp(s,"display status") ||
        !strcmp(s,"display stats")) return STATUS;
    if (!strcmp(s,"display planes")) return DISPLAY_PLANES;
    if (!strcmp(s,"display direct on") || !strcmp(s,"display direct off")) {
        line->value = !strcmp(s,"display direct on");
        return DISPLAY_DIRECT;
    }
    if (!strcmp(s,"dma status") || !strcmp(s,"dma stats") ||
        !strcmp(s,"dma profile") || !strcmp(s,"dma channels")) return DMA_REPORT;
    if (!strcmp(s,"dma bench")) return DMA_BENCH;
    if (!strcmp(s,"memory status") || !strcmp(s,"memory stats") ||
        !strcmp(s,"memory pools")) return MEMORY_REPORT;
    if (!strncmp(s,"dma mode ",9)) {
        const char *modes[] = {"auto","cpu","dma"};
        for (unsigned i = 0; i < 3; ++i)
            if (!strcmp(s+9,modes[i])) {
                line->value = i;
                return DMA_MODE;
            }
        return UNKNOWN;
    }
    if (!strcmp(s,"clocks")) return CLOCKS;
    if (!strcmp(s,"monitor") || !strcmp(s,"tasks")) return MONITOR;
    if (!strcmp(s,"retry")) return RETRY;
    if (!strcmp(s,"reset")) return RESET_BOOT;
    if (!strcmp(s,"profile") || !strcmp(s,"gfx profile")) return PROFILE;
    if (!strcmp(s,"stats") || !strcmp(s,"gfx stats")) return STATS_CMD;
    if (!strcmp(s,"bench") || !strcmp(s,"bench cached") || !strcmp(s,"gfx bench")) return BENCH_CMD;
    if (!strcmp(s,"mode mailbox")) return MODE_MAILBOX;
    if (!strcmp(s,"mode fifo")) return MODE_FIFO;
    if (!strcmp(s,"demo plots")) return DEMO_PLOTS;
    if (!strcmp(s,"demo images")) return DEMO_IMAGES;
    if (!strcmp(s,"demo camera") || !strcmp(s,"demo dashboard")) return DEMO_CAMERA;
    if (!strcmp(s,"demo preview")) return DEMO_PREVIEW;
    if (!strcmp(s,"demo yolo")) return DEMO_YOLO;
    if (!strcmp(s,"demo segmentation") || !strcmp(s,"ai start")) return AI_START;
    if (!strcmp(s,"ai stop")) return AI_STOP;
    if (!strcmp(s,"ai status")) return AI_STATUS;
    if (!strcmp(s,"ai alignment")) return AI_ALIGNMENT;
    if (!strcmp(s,"ai bench")) return AI_BENCH;
    if (!strcmp(s,"ai profile")) return AI_PROFILE;
    if (!strcmp(s,"ai stats")) return AI_STATS;
    if (!strcmp(s,"ai models") || !strcmp(s,"ai cache")) return AI_MODELS;
    static const struct { const char *name; unsigned scene; } demos[] = {
        {"demo faces",FACES},{"demo classify",CLASSIFY},{"demo pose",POSE},
        {"demo tracking",TRACKING},{"demo depth",DEPTH},{"demo pose6d",POSE6D}
    };
    for (unsigned i = 0; i < sizeof(demos)/sizeof(*demos); ++i)
        if (!strcmp(s,demos[i].name)) {
            line->value = demos[i].scene;
            return DEMO_VISION;
        }
    static const struct { const char *key; enum Input command; } switches[] = {
        {"ai fullscreen ",AI_FULLSCREEN},{"ai overlay ",AI_OVERLAY},{"ai grid ",AI_GRID},
        {"ai pixelate ",AI_PIXELATE},{"ai contours ",AI_CONTOURS}
    };
    for (unsigned i = 0; i < sizeof(switches)/sizeof(*switches); ++i) {
        size_t len = strlen(switches[i].key);
        if (strncmp(s,switches[i].key,len)) continue;
        line->value = !strcmp(s+len,"on");
        return line->value || !strcmp(s+len,"off") ? switches[i].command : UNKNOWN;
    }
    if (!strcmp(s,"ai freeze") || !strcmp(s,"ai resume")) {
        line->value = s[3] == 'f';
        return AI_FREEZE;
    }
    if (!strcmp(s,"ai palette gray") || !strcmp(s,"ai palette color")) {
        line->value = s[11] == 'g';
        return AI_PALETTE;
    }
    if (!strncmp(s,"ai line ",8)) {
        const char *p = s+8;
        return number(&p,1,99,&line->value) && !*p ? AI_LINE : UNKNOWN;
    }
    if (!strncmp(s,"ai lens ",8)) {
        const char *p = s+8;
        if (!strcmp(p,"default")) {
            memset(line->lens,0,sizeof(line->lens));
            return AI_LENS;
        }
        for (unsigned i = 0; i < 4; ++i)
            if (!number(&p,i<2 ? 50 : 0,i<2 ? 4096 : i==2 ? 639 : 359,&line->lens[i]) ||
                (i<3 && *p++ != ' ')) return UNKNOWN;
        return *p ? UNKNOWN : AI_LENS;
    }
    if (!strcmp(s,"ai threshold")) {
        line->value = 0; /* query */
        return AI_THRESHOLD;
    }
    if (!strncmp(s,"ai threshold ",13)) {
        const char *p = s+13;
        return number(&p,1,100,&line->value) && !*p ? AI_THRESHOLD : UNKNOWN;
    }
    if (!strncmp(s,"camera ",7)) {
        s += 7;
        if (!strcmp(s,"probe")) return CAM_PROBE;
        if (!strcmp(s,"start")) return CAM_START;
        if (!strcmp(s,"stop")) return CAM_STOP;
        if (!strcmp(s,"test")) return CAM_TEST;
        if (!strcmp(s,"pattern")) return CAM_PATTERN;
        if (!strcmp(s,"gray")) return CAM_GRAY;
        if (!strcmp(s,"rgb")) return CAM_RGB;
        if (!strcmp(s,"dss")) return CAM_DSS;
        if (!strcmp(s,"raw")) return CAM_RAW;
        if (!strcmp(s,"status") || !strcmp(s,"stats")) return CAM_STATUS;
        if (!strcmp(s,"modes")) return CAM_MODES;
        if (!strcmp(s,"bench")) return CAM_BENCH;
        return setting(line,s);
    }
    return UNKNOWN;
}

static enum Input recall(CommandLine *line, bool older)
{
    if (older) {
        if (line->depth == line->count) return IGNORE;
        if (!line->depth) {
            strcpy(line->draft,line->bytes);
            line->draftCursor = line->cursor;
        }
        ++line->depth;
    } else {
        if (!line->depth) return IGNORE;
        --line->depth;
    }
    unsigned pos = (line->next+HISTORY-line->depth)%HISTORY;
    strcpy(line->bytes,line->depth ? line->history[pos] : line->draft);
    line->used = strlen(line->bytes);
    line->cursor = line->depth ? line->used : line->draftCursor;
    return REDRAW;
}

static enum Input escapeKey(CommandLine *line, uint8_t ch)
{
    if (line->escape == 1) {
        line->escape = (ch == '[' || ch == 'O') ? 2 : 0;
        line->parameter = 0;
        return IGNORE;
    }
    /* Consume the entire CSI, including unsupported modifier sequences. */
    if (ch < 0x40) {
        if (ch >= '0' && ch <= '9' && line->parameter < 10)
            line->parameter = line->parameter*10 + ch-'0';
        else
            line->parameter = 100;
        return IGNORE;
    }
    line->escape = 0;
    unsigned p = line->parameter;
    if (ch == '~') {
        if (p == 1 || p == 7) ch = 'H';
        else if (p == 4 || p == 8) ch = 'F';
        else if (p == 3 && line->cursor < line->used) {
            memmove(line->bytes+line->cursor,line->bytes+line->cursor+1,line->used-line->cursor);
            --line->used;
            return REDRAW;
        } else return IGNORE;
    } else if (p > 1) return IGNORE;
    switch (ch) {
    case 'A': return recall(line,true);
    case 'B': return recall(line,false);
    case 'C': if (line->cursor < line->used) ++line->cursor; break;
    case 'D': if (line->cursor) --line->cursor; break;
    case 'H': line->cursor = 0; break;
    case 'F': line->cursor = line->used; break;
    default: return IGNORE;
    }
    return REDRAW;
}

enum Input commandInput(CommandLine *line, uint8_t ch)
{
    bool crlf = line->cr && ch == '\n';
    line->cr = ch == '\r';
    if (crlf) return IGNORE;
    if (ch == '\r' || ch == '\n' || ch == 3 || ch == 21) {
        enum Input result = ch == 21 ? REDRAW : ch == 3 ? EMPTY : line->overflow ? TOO_LONG : parse(line);
        line->used = line->cursor = line->escape = line->depth = 0;
        line->bytes[0] = '\0';
        line->overflow = false;
        return result;
    }
    /* Discard the entire overlong line, including any command suffix. */
    if (line->overflow) return IGNORE;
    if (ch == 27) {
        line->escape = 1;
        return IGNORE;
    }
    if (line->escape) return escapeKey(line,ch);
    if (ch == '\b' || ch == 127) {
        if (!line->cursor) return IGNORE;
        memmove(line->bytes+line->cursor-1,line->bytes+line->cursor,line->used-line->cursor+1);
        --line->cursor;
        --line->used;
        return line->cursor == line->used ? ERASE : REDRAW;
    }
    if (ch < 32 || ch > 126) return IGNORE;
    if (line->used == sizeof(line->bytes)-1) {
        line->overflow = true;
        return IGNORE;
    }
    memmove(line->bytes+line->cursor+1,line->bytes+line->cursor,line->used-line->cursor+1);
    line->bytes[line->cursor++] = ch;
    ++line->used;
    return line->cursor == line->used ? ECHO : REDRAW;
}

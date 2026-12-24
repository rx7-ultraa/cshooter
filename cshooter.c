/* cshooter - a tiny monochrome terminal space shooter
 * build: gcc -O2 -o cshooter cshooter.c
 */
#define _DEFAULT_SOURCE
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

#define W 80                 /* playfield width in pixels */
#define H 44                 /* height in pixels (2 per text row) */
#define MAX_WAVE 10
#define MAX_SHOTS 32
#define MAX_ROWS 5
#define COLS 8
#define SHIP_W 7
#define SHIP_H 4
#define SHIP_Y (H - SHIP_H - 1)
#define FLEET_FLOOR 30       /* the fleet never drops below this line */

typedef struct { float x, y; int on; int seen; } Shot;   /* seen: autopilot */
#define BLIND_CHANCE (13 + 2 * wave)  /* tuned for about 90% dodged overall */
#define LOOKAHEAD 40         /* frames the autopilot plans ahead */
enum { PLAY, OVER, WIN };

static const char *SHIP[SHIP_H] = {
    "...#...",
    "..###..",
    "#######",
    "##.#.##",
};
static const char *ALIEN[2][3] = {
    { ".###.", "#.#.#", "#...#" },
    { ".###.", "#.#.#", ".#.#." },
};

static unsigned char px[H][W];
static Shot mine[MAX_SHOTS], theirs[MAX_SHOTS];
static int alive[MAX_ROWS][COLS];
static int own_score;        /* points made without autopilot */
static int state, wave, score, high, rows, left_alive;
static int fleet_x, fleet_y, fleet_dir, anim, tick, banner;
static float ship_x;
static int ship_dir, autopilot, threats;
static struct termios old_term;
static volatile sig_atomic_t quit;

/* ---------- high score ---------- */

static const char *score_path(void) {
    static char path[512];
    const char *home = getenv("HOME");
    snprintf(path, sizeof path, "%s/.cshooter_highscore", home ? home : ".");
    return path;
}

static void load_high(void) {
    FILE *f = fopen(score_path(), "r");
    if (!f) return;
    if (fscanf(f, "%d", &high) != 1) high = 0;
    fclose(f);
}

static void save_high(void) {
    FILE *f = fopen(score_path(), "w");
    if (!f) return;
    fprintf(f, "%d\n", high);
    fclose(f);
}

/* ---------- terminal ---------- */

static void on_signal(int sig) { (void)sig; quit = 1; }

static void restore_term(void) {
    tcsetattr(STDIN_FILENO, TCSAFLUSH, &old_term);
    fputs("\033[?25h\033[?1049l", stdout);
    fflush(stdout);
}

static void setup_term(void) {
    struct termios t;
    tcgetattr(STDIN_FILENO, &old_term);
    atexit(restore_term);
    t = old_term;
    t.c_lflag &= ~(ICANON | ECHO);
    t.c_cc[VMIN] = 0;
    t.c_cc[VTIME] = 0;
    tcsetattr(STDIN_FILENO, TCSAFLUSH, &t);
    signal(SIGINT, on_signal);
    signal(SIGTERM, on_signal);
    signal(SIGHUP, on_signal);
    fputs("\033[?1049h\033[?25l\033[2J", stdout);
}

/* ---------- game logic ---------- */

static void start_wave(int w) {
    wave = w;
    rows = 2 + (w - 1) / 3;                 /* 2 rows up to 5 */
    left_alive = rows * COLS;
    for (int r = 0; r < MAX_ROWS; r++)
        for (int c = 0; c < COLS; c++)
            alive[r][c] = r < rows;
    fleet_x = 8;
    fleet_y = 1;
    fleet_dir = 1;
    memset(mine, 0, sizeof mine);
    memset(theirs, 0, sizeof theirs);
    banner = 45;                            /* short pause: "WAVE n" */
}

static void new_game(void) {
    score = 0;
    own_score = 0;
    tick = 0;
    ship_x = (W - SHIP_W) / 2;
    ship_dir = 1;
    state = PLAY;
    start_wave(1);
}

static void fire(Shot *list, int max, float x, float y) {
    for (int i = 0; i < max; i++)
        if (!list[i].on) {
            list[i] = (Shot){ x, y, 1, 0 };
            return;
        }
}

static void end_game(int result) {
    state = result;
    tick = 0;
    save_high();
}

static int hits_ship(int x, int y) {
    int dx = x - (int)ship_x, dy = y - SHIP_Y;
    return dx >= 0 && dx < SHIP_W && dy >= 0 && dy < SHIP_H && SHIP[dy][dx] == '#';
}

/* frames until bullet b hits if the ship heads in dir, or LOOKAHEAD if never */
static int frames_to_hit(const Shot *b, int dir) {
    float x = ship_x, y = b->y, step = (0.45f + wave * 0.06f) / 2;
    for (int t = 1; t < LOOKAHEAD; t++) {
        x += dir * 0.8f;
        if (x < 0) x = 0;
        if (x > W - SHIP_W) x = W - SHIP_W;
        for (int s = 0; s < 2; s++) {
            y += step;
            int dx = (int)b->x - (int)x, dy = (int)y - SHIP_Y;
            if (dx >= 0 && dx < SHIP_W && dy >= 0 && dy < SHIP_H &&
                SHIP[dy][dx] == '#') return t;
        }
    }
    return LOOKAHEAD;
}

static void steer_auto(void) {
    /* when a bullet first threatens the ship, decide if the pilot notices it */
    for (int i = 0; i < MAX_SHOTS; i++)
        if (theirs[i].on && !theirs[i].seen &&
            frames_to_hit(&theirs[i], 0) < 14) {
            theirs[i].seen = rand() % 100 < BLIND_CHANCE ? -1 : 1;
            threats++;
        }

    /* head for the nearest column of enemies */
    int mid = (int)ship_x + SHIP_W / 2, want = 0, best = W * 2;
    for (int c = 0; c < COLS; c++)
        for (int r = 0; r < rows; r++)
            if (alive[r][c]) {
                int d = fleet_x + c * 8 + 2 - mid;
                if (abs(d) < best) {
                    best = abs(d);
                    want = d > 1 ? 1 : d < -1 ? -1 : 0;
                }
                break;
            }

    /* pick the move that stays safe longest; on a tie, go hunting */
    int top = -1;
    for (int dir = -1; dir <= 1; dir++) {
        int safe = LOOKAHEAD;
        for (int i = 0; i < MAX_SHOTS; i++)
            if (theirs[i].on && theirs[i].seen >= 0) {
                int t = frames_to_hit(&theirs[i], dir);
                if (t < safe) safe = t;
            }
        int rank = safe * 4 + (dir == want ? 2 : dir == 0 ? 1 : 0);
        if (rank > top) { top = rank; ship_dir = dir; }
    }
}

static int hit_alien(int x, int y) {
    for (int r = 0; r < rows; r++)
        for (int c = 0; c < COLS; c++) {
            int ax = fleet_x + c * 8, ay = fleet_y + r * 5;
            if (alive[r][c] && x >= ax && x < ax + 5 && y >= ay && y < ay + 3) {
                alive[r][c] = 0;
                left_alive--;
                score += 10 * wave;
                if (!autopilot) {           /* only your own points count */
                    own_score += 10 * wave;
                    if (own_score > high) high = own_score;
                }
                return 1;
            }
        }
    return 0;
}

static void march(void) {
    int lo = COLS, hi = -1, bottom = 0;
    for (int r = 0; r < rows; r++)
        for (int c = 0; c < COLS; c++)
            if (alive[r][c]) {
                if (c < lo) lo = c;
                if (c > hi) hi = c;
                bottom = r;
            }
    int next = fleet_x + fleet_dir * 2;
    if (next + lo * 8 < 0 || next + hi * 8 + 5 > W) {
        fleet_dir = -fleet_dir;
        if (fleet_y + bottom * 5 + 3 + 2 <= FLEET_FLOOR) fleet_y += 2;
    } else {
        fleet_x = next;
    }
    anim ^= 1;
}

static void enemy_fire(void) {
    int active = 0;
    for (int i = 0; i < MAX_SHOTS; i++) active += theirs[i].on;
    if (active >= 2 + wave) return;
    if (rand() % 100 >= 3 + wave) return;   /* chance per frame */

    int c = rand() % COLS;
    /* later waves aim at you more often */
    if (rand() % 100 < wave * 5) {
        int aim = ((int)ship_x + SHIP_W / 2 - fleet_x) / 8;
        if (aim >= 0 && aim < COLS) c = aim;
    }
    for (int r = rows - 1; r >= 0; r--)
        if (alive[r][c]) {
            fire(theirs, MAX_SHOTS, fleet_x + c * 8 + 2, fleet_y + r * 5 + 3);
            return;
        }
}

static void update(void) {
    tick++;
    if (state != PLAY) return;

    if (autopilot) steer_auto();

    /* the ship glides by itself and bounces off the walls */
    ship_x += ship_dir * 0.8f;
    if (ship_x <= 0) { ship_x = 0; if (ship_dir < 0) ship_dir = 1; }
    if (ship_x >= W - SHIP_W) { ship_x = W - SHIP_W; if (ship_dir > 0) ship_dir = -1; }

    if (banner > 0) { banner--; return; }

    if (tick % 8 == 0)                      /* automatic gun */
        fire(mine, MAX_SHOTS, (int)ship_x + SHIP_W / 2, SHIP_Y - 1);

    int delay = 14 - wave;                  /* fleet speeds up each wave */
    if (left_alive <= COLS / 2) delay /= 2;
    if (delay < 2) delay = 2;
    if (tick % delay == 0) march();

    enemy_fire();

    /* move bullets in small steps so they never skip over a target */
    for (int i = 0; i < MAX_SHOTS; i++) {
        for (int s = 0; s < 3 && mine[i].on; s++) {
            mine[i].y -= 0.5f;
            if (mine[i].y < 0) mine[i].on = 0;
            else if (hit_alien((int)mine[i].x, (int)mine[i].y)) mine[i].on = 0;
        }
        float speed = 0.45f + wave * 0.06f;
        for (int s = 0; s < 2 && theirs[i].on; s++) {
            theirs[i].y += speed / 2;
            if (theirs[i].y >= H) theirs[i].on = 0;
            else if (hits_ship((int)theirs[i].x, (int)theirs[i].y)) {
                end_game(OVER);
                return;
            }
        }
    }

    if (left_alive == 0) {
        if (wave >= MAX_WAVE) end_game(WIN);
        else start_wave(wave + 1);
    }
}

/* ---------- drawing ---------- */

static void plot(int x, int y) {
    if (x >= 0 && x < W && y >= 0 && y < H) px[y][x] = 1;
}

static void sprite(const char *const *rowsp, int h, int x, int y) {
    for (int r = 0; r < h; r++)
        for (int c = 0; rowsp[r][c]; c++)
            if (rowsp[r][c] == '#') plot(x + c, y + r);
}

/* 5x5 font, only the letters we need; each number is one row of 5 bits */
static const struct { char ch; unsigned char row[5]; } FONT[] = {
    {'A', {14,17,31,17,17}}, {'E', {31,16,30,16,31}}, {'G', {15,16,19,17,15}},
    {'I', {31,4,4,4,31}},    {'M', {17,27,21,17,17}}, {'N', {17,25,21,19,17}},
    {'O', {14,17,17,17,14}}, {'R', {30,17,30,18,17}}, {'U', {17,17,17,17,14}},
    {'V', {17,17,17,10,4}},  {'W', {17,17,21,27,17}}, {'Y', {17,10,4,4,4}},
    {'!', {4,4,4,0,4}},
};

static void big_text(const char *s, int y, int scale) {
    int x = (W - ((int)strlen(s) * 6 - 1) * scale) / 2;
    for (; *s; s++, x += 6 * scale)
        for (size_t f = 0; f < sizeof FONT / sizeof *FONT; f++) {
            if (FONT[f].ch != *s) continue;
            for (int r = 0; r < 5 * scale; r++)
                for (int c = 0; c < 5 * scale; c++)
                    if (FONT[f].row[r / scale] & (16 >> (c / scale)))
                        plot(x + c, y + r);
        }
}

static void draw(void) {
    static char out[16384];
    int n = 0;
    memset(px, 0, sizeof px);

    if (state == PLAY) {
        sprite(SHIP, SHIP_H, (int)ship_x, SHIP_Y);
        for (int r = 0; r < rows; r++)
            for (int c = 0; c < COLS; c++)
                if (alive[r][c])
                    sprite(ALIEN[anim], 3, fleet_x + c * 8, fleet_y + r * 5);
        for (int i = 0; i < MAX_SHOTS; i++) {
            if (mine[i].on) {
                plot((int)mine[i].x, (int)mine[i].y);
                plot((int)mine[i].x, (int)mine[i].y + 1);
            }
            if (theirs[i].on) {
                plot((int)theirs[i].x, (int)theirs[i].y);
                plot((int)theirs[i].x, (int)theirs[i].y - 1);
            }
        }
    } else if (state == OVER) {
        big_text("GAME OVER", 16, 1);
    } else if ((tick / 8) % 2 == 0) {       /* flashing win screen */
        big_text("YOU", 8, 3);
        big_text("WINN!", 26, 2);
    }

    n += sprintf(out + n, "\033[H\033[7m  SCORE %06d            HIGHSCORE %06d"
                          "            WAVE %2d/%-2d     %s  \033[0m\r\n",
                 score, high, wave, MAX_WAVE, autopilot ? "[AUTO]" : "      ");

    for (int y = 0; y < H; y += 2) {
        for (int x = 0; x < W; x++) {
            int top = px[y][x], bot = px[y + 1][x];
            const char *g = top && bot ? "█" : top ? "▀" : bot ? "▄" : " ";
            n += sprintf(out + n, "%s", g);
        }
        n += sprintf(out + n, "\r\n");
    }

    const char *msg = "  <- ->: steer   S: hold still   A: autopilot   Q: quit";
    if (state != PLAY) msg = "  R: play again   Q: quit";
    n += sprintf(out + n, "%-79s", msg);

    if (state == PLAY && banner > 0)
        n += sprintf(out + n, "\033[14;34H== WAVE %d ==", wave);

    fwrite(out, 1, n, stdout);
    fflush(stdout);
}

/* ---------- input ---------- */

static void input(void) {
    char buf[64];
    int n = (int)read(STDIN_FILENO, buf, sizeof buf);
    for (int i = 0; i < n; i++) {
        char k = buf[i];
        if (k == '\033' && i + 2 < n && (buf[i + 1] == '[' || buf[i + 1] == 'O')) {
            k = buf[i + 2] == 'C' ? '>' : buf[i + 2] == 'D' ? '<'
              : buf[i + 2] == 'B' ? 's' : 0;
            i += 2;
        }
        if (k == 'q' || k == 'Q') quit = 1;
        else if (k == 'a' || k == 'A') autopilot = !autopilot;
        else if (k == '<') { ship_dir = -1; autopilot = 0; }
        else if (k == '>') { ship_dir = 1; autopilot = 0; }
        else if (k == 's' || k == 'S') { ship_dir = 0; autopilot = 0; }
        else if ((k == 'r' || k == 'R') && state != PLAY) new_game();
    }
}

int main(void) {
    struct winsize ws;
    if (!isatty(STDIN_FILENO) || !isatty(STDOUT_FILENO)) {
        fputs("cshooter needs a real terminal.\n", stderr);
        return 1;
    }
    if (ioctl(STDOUT_FILENO, TIOCGWINSZ, &ws) == 0 && (ws.ws_col < W || ws.ws_row < 24)) {
        fprintf(stderr, "Terminal is %dx%d, need at least %dx24.\n",
                ws.ws_col, ws.ws_row, W);
        return 1;
    }

    srand((unsigned)time(NULL));
    load_high();
    setup_term();
    new_game();
#ifdef TEST_WIN
    wave = MAX_WAVE; left_alive = 0; banner = 0;
#endif

    struct timespec frame = { 0, 33000000L };   /* about 30 fps */
    while (!quit) {
        input();
        update();
        draw();
        nanosleep(&frame, NULL);
    }
    save_high();
    return 0;
}

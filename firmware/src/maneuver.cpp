#include "maneuver.h"
#include <math.h>

namespace
{
    // All shapes are described on a 48 x 48 grid and scaled to the requested size.
    // Left-hand shapes are drawn as is; right-hand ones mirror the x axis.
    struct Painter
    {
        LGFX_Sprite &c;
        int ox, oy;
        float k;
        bool mirror;
        uint16_t col;
        uint16_t dim;
        uint16_t bg;

        int X(float x) const { return static_cast<int>(lroundf(ox + (mirror ? 48.0f - x : x) * k)); }
        int Y(float y) const { return static_cast<int>(lroundf(oy + y * k)); }

        void line(float x0, float y0, float x1, float y1, uint16_t color, float w = 7.0f)
        {
            c.drawWideLine(X(x0), Y(y0), X(x1), Y(y1), w * k * 0.5f, color);
        }

        // Arrow head with its tip at (tx, ty), pointing along (dx, dy). In grid
        // coordinates, so the mirror flag has to be applied to the direction too.
        void head(float tx, float ty, float dx, float dy, uint16_t color, float len = 13.0f, float half = 9.0f)
        {
            const float n = sqrtf(dx * dx + dy * dy);
            dx /= n;
            dy /= n;
            const float bx = tx - dx * len, by = ty - dy * len;
            const float px = -dy, py = dx;
            c.fillTriangle(X(tx), Y(ty), X(bx + px * half), Y(by + py * half), X(bx - px * half), Y(by - py * half),
                           color);
        }

        void dot(float cx, float cy, float r, uint16_t color)
        {
            c.fillCircle(X(cx), Y(cy), static_cast<int>(lroundf(r * k)), color);
        }
    };

    void straight(Painter &p)
    {
        p.line(24, 46, 24, 12, p.col);
        p.head(24, 2, 0, -1, p.col);
    }

    // Turn left (mirrored by the caller for right): stem, corner, horizontal leg.
    void turn(Painter &p)
    {
        p.line(32, 46, 32, 24, p.col);
        p.line(32, 24, 16, 24, p.col);
        p.dot(32, 24, 3.5f, p.col);
        p.head(3, 24, -1, 0, p.col);
    }

    void slight(Painter &p)
    {
        p.line(30, 46, 30, 30, p.col);
        p.line(30, 30, 17, 14, p.col);
        p.dot(30, 30, 3.5f, p.col);
        p.head(9, 3, -0.65f, -0.76f, p.col);
    }

    void sharp(Painter &p)
    {
        p.line(32, 46, 32, 14, p.col);
        p.line(32, 14, 17, 29, p.col);
        p.dot(32, 14, 3.5f, p.col);
        p.head(7, 42, -0.7f, 0.7f, p.col);
    }

    void uturn(Painter &p)
    {
        p.line(33, 46, 33, 19, p.col);
        p.line(33, 19, 28, 10, p.col);
        p.line(28, 10, 20, 10, p.col);
        p.line(20, 10, 15, 19, p.col);
        p.line(15, 19, 15, 30, p.col);
        p.head(15, 44, 0, 1, p.col);
    }

    void roundabout(Painter &p, bool clockwise, uint8_t exitNo)
    {
        const float cx = 24, cy = 20, r = 10.5f;
        p.dot(cx, cy, r, p.col);
        p.dot(cx, cy, r - 5.0f, p.bg);
        p.line(24, 46, 24, 31, p.col); // entry from the bottom

        // Direction of the taken exit relative to straight on (up), positive = to the right.
        // Traffic circulating clockwise meets the first exit on the left.
        static const float cwAngles[] = {-90, 0, 90, 150, -150, -45, 45};
        static const float ccwAngles[] = {90, 0, -90, -150, 150, 45, -45};
        const int idx = exitNo == 0 ? 1 : (exitNo > 7 ? 6 : exitNo - 1);
        const float a = (clockwise ? cwAngles : ccwAngles)[idx] * 0.0174533f;
        // This shape is symmetrical, so the mirror flag is not used; undo it for the angle.
        const float sgn = p.mirror ? -1.0f : 1.0f;
        const float dx = sinf(a) * sgn, dy = -cosf(a);
        const float ex = cx + dx * (r + 15), ey = cy + dy * (r + 15);
        p.line(cx + dx * (r - 1), cy + dy * (r - 1), ex - dx * 6, ey - dy * 6, p.col);
        p.head(ex, ey, dx, dy, p.col, 11, 8);
    }

    void merge(Painter &p)
    {
        p.line(10, 46, 24, 28, p.dim);
        p.line(24, 46, 24, 12, p.col);
        p.head(24, 2, 0, -1, p.col);
    }

    void fork(Painter &p) // keep left: the right branch is the road not taken
    {
        p.line(24, 46, 24, 28, p.col);
        p.line(24, 28, 37, 12, p.dim);
        p.line(24, 28, 12, 14, p.col);
        p.head(8, 5, -0.6f, -0.8f, p.col);
    }

    void exitRamp(Painter &p) // exit left: the main road continues straight (dim)
    {
        p.line(30, 46, 30, 2, p.dim);
        p.line(30, 34, 16, 16, p.col);
        p.head(11, 7, -0.6f, -0.8f, p.col);
        p.line(30, 46, 30, 34, p.col);
    }

    void pin(Painter &p, float shift)
    {
        const float cx = 24 + shift;
        p.dot(cx, 17, 10, p.col);
        p.c.fillTriangle(p.X(cx - 9), p.Y(21), p.X(cx + 9), p.Y(21), p.X(cx), p.Y(42), p.col);
        p.dot(cx, 17, 4, p.bg);
    }
}

void drawManeuver(LGFX_Sprite &c, int x, int y, int size, uint8_t code, uint8_t exitNo, uint16_t color, uint16_t dim)
{
    Painter p{c, x, y, size / 48.0f, false, color, dim, TFT_BLACK};
    switch (code)
    {
    case MAN_DEPART:
    case MAN_STRAIGHT:
        straight(p);
        break;
    case MAN_LEFT:
        turn(p);
        break;
    case MAN_RIGHT:
        p.mirror = true;
        turn(p);
        break;
    case MAN_SLIGHT_LEFT:
        slight(p);
        break;
    case MAN_SLIGHT_RIGHT:
        p.mirror = true;
        slight(p);
        break;
    case MAN_SHARP_LEFT:
        sharp(p);
        break;
    case MAN_SHARP_RIGHT:
        p.mirror = true;
        sharp(p);
        break;
    case MAN_UTURN_LEFT:
        uturn(p);
        break;
    case MAN_UTURN_RIGHT:
        p.mirror = true;
        uturn(p);
        break;
    case MAN_ROUNDABOUT_CW:
        roundabout(p, true, exitNo);
        break;
    case MAN_ROUNDABOUT_CCW:
        roundabout(p, false, exitNo);
        break;
    case MAN_MERGE:
        merge(p);
        break;
    case MAN_FORK_LEFT:
        fork(p);
        break;
    case MAN_FORK_RIGHT:
        p.mirror = true;
        fork(p);
        break;
    case MAN_EXIT_LEFT:
        exitRamp(p);
        break;
    case MAN_EXIT_RIGHT:
        p.mirror = true;
        exitRamp(p);
        break;
    case MAN_ARRIVE:
        pin(p, 0);
        break;
    case MAN_ARRIVE_LEFT:
        pin(p, -8);
        break;
    case MAN_ARRIVE_RIGHT:
        pin(p, 8);
        break;
    default:
        break;
    }
}

const char *maneuverName(uint8_t code)
{
    static const char *const names[] = {"none",       "depart",     "straight",   "slight left", "left",
                                        "sharp left", "slight right", "right",      "sharp right", "u-turn left",
                                        "u-turn right", "roundabout cw", "roundabout ccw", "merge", "fork left",
                                        "fork right", "exit left",  "exit right", "arrive",      "arrive left",
                                        "arrive right"};
    return code <= MAN_LAST ? names[code] : "?";
}

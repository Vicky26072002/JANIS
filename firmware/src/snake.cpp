#include "snake.h"
#include "display.h"
#include <Preferences.h>

namespace
{
    constexpr int CELL = 8;
    constexpr int COLS = UI_W / CELL;        // 16
    constexpr int TOP = 16;                  // score bar height
    constexpr int ROWS = (UI_H - TOP) / CELL; // 14
    constexpr int MAX_LEN = COLS * ROWS;

    struct Pt
    {
        int8_t x, y;
    };

    Pt body[MAX_LEN]; // body[0] is the head
    int length;
    Pt dir, pendingDir, food;
    bool alive, paused;
    int score, best = 0;
    uint32_t lastStepMs;
    bool bestLoaded = false;

    bool onSnake(Pt p, int from = 0)
    {
        for (int i = from; i < length; i++)
            if (body[i].x == p.x && body[i].y == p.y)
                return true;
        return false;
    }

    void placeFood()
    {
        if (length >= MAX_LEN)
            return;
        do
        {
            food.x = random(COLS);
            food.y = random(ROWS);
        } while (onSnake(food));
    }

    uint32_t stepInterval()
    {
        const int ms = 220 - score * 6; // speeds up as the snake grows
        return ms < 70 ? 70 : ms;
    }

    void saveBest()
    {
        Preferences p;
        p.begin("snake", false);
        p.putInt("best", best);
        p.end();
    }

    void step()
    {
        dir = pendingDir;
        Pt head = {static_cast<int8_t>(body[0].x + dir.x), static_cast<int8_t>(body[0].y + dir.y)};

        const bool hitWall = head.x < 0 || head.y < 0 || head.x >= COLS || head.y >= ROWS;
        const bool grow = !hitWall && head.x == food.x && head.y == food.y;
        // The tail cell is vacated this step unless we are growing.
        const int checkLen = grow ? length : length - 1;
        bool hitSelf = false;
        for (int i = 0; i < checkLen; i++)
            hitSelf |= body[i].x == head.x && body[i].y == head.y;

        if (hitWall || hitSelf)
        {
            alive = false;
            if (score > best)
            {
                best = score;
                saveBest();
            }
            return;
        }

        if (grow && length < MAX_LEN)
            length++;
        for (int i = length - 1; i > 0; i--)
            body[i] = body[i - 1];
        body[0] = head;

        if (grow)
        {
            score++;
            placeFood();
        }
    }
}

void snakeStart()
{
    if (!bestLoaded)
    {
        Preferences p;
        p.begin("snake", false);
        best = p.getInt("best", 0);
        p.end();
        bestLoaded = true;
    }
    length = 4;
    for (int i = 0; i < length; i++)
        body[i] = {static_cast<int8_t>(COLS / 2 - i), static_cast<int8_t>(ROWS / 2)};
    dir = pendingDir = {1, 0};
    score = 0;
    alive = true;
    paused = false;
    placeFood();
    lastStepMs = millis();
}

void snakeHandle(const ButtonEvent &ev)
{
    if (ev.action != ACT_DOWN)
        return;

    if (!alive)
    {
        if (ev.button == BTN_OK)
            snakeStart();
        return;
    }

    Pt want = pendingDir;
    switch (ev.button)
    {
    case BTN_UP:
        want = {0, -1};
        break;
    case BTN_DOWN:
        want = {0, 1};
        break;
    case BTN_LEFT:
        want = {-1, 0};
        break;
    case BTN_RIGHT:
        want = {1, 0};
        break;
    case BTN_OK:
        paused = !paused;
        lastStepMs = millis();
        return;
    default:
        return;
    }
    // Refuse a direct reversal into the neck.
    if (want.x != -dir.x || want.y != -dir.y)
        pendingDir = want;
}

void snakeUpdate()
{
    if (!alive || paused)
        return;
    if (millis() - lastStepMs >= stepInterval())
    {
        lastStepMs = millis();
        step();
    }
}

void snakeDraw()
{
    canvas.fillScreen(TFT_BLACK);

    canvas.fillRect(0, 0, UI_W, TOP - 1, canvas.color565(40, 40, 40));
    canvas.setFont(&fonts::Font2);
    canvas.setTextColor(TFT_WHITE);
    canvas.setTextDatum(textdatum_t::top_left);
    canvas.drawString(String("Score ") + score, 3, 0);
    canvas.setTextDatum(textdatum_t::top_right);
    canvas.drawString(String("Best ") + best, UI_W - 3, 0);

    canvas.fillRect(food.x * CELL + 1, TOP + food.y * CELL + 1, CELL - 2, CELL - 2, TFT_RED);
    for (int i = 0; i < length; i++)
    {
        const uint16_t c = (i == 0) ? TFT_GREENYELLOW : TFT_GREEN;
        canvas.fillRect(body[i].x * CELL, TOP + body[i].y * CELL, CELL - 1, CELL - 1, c);
    }

    if (!alive || paused)
    {
        canvas.fillRect(10, 46, UI_W - 20, 48, TFT_BLACK);
        canvas.drawRect(10, 46, UI_W - 20, 48, TFT_WHITE);
        canvas.setTextDatum(textdatum_t::middle_center);
        canvas.setFont(&fonts::Font2);
        canvas.drawString(alive ? "Paused" : "Game over", UI_W / 2, 60);
        canvas.drawString(alive ? "OK: resume" : "OK: play again", UI_W / 2, 80);
    }
}

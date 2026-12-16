// A small PDF writer for the reports: A4 pages, the standard Helvetica and Courier fonts (no font is embedded),
// text in the Windows-1252 code page (other letters lose their accents: ș is s), filled rectangles and lines, and a
// flowing layout with word wrap and page breaks.
#include "app.h"
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define PAGE_W 595.0
#define PAGE_H 842.0

struct Pdf {
    char *page; size_t plen, pcap;          // the current page's content stream
    char **pages; size_t *page_len; int npages;
    double y;                               // the flow's position (from the top)
    double margin;
    const char *footer;
};

// Helvetica's widths (1/1000 of the size) for 32..126; Helvetica-Bold is about 5% wider; Courier is 600.
static const short HelvW[95] = {
    278,278,355,556,556,889,667,191,333,333,389,584,278,333,278,278,556,556,556,556,556,556,556,556,556,556,278,278,584,584,584,556,
    1015,667,667,722,722,667,611,778,722,278,500,667,556,833,722,778,667,778,722,667,611,722,667,944,667,667,611,278,278,278,469,556,
    333,556,556,500,556,556,278,556,556,222,222,500,222,833,556,556,556,556,333,500,278,556,500,722,500,500,500,334,260,334,584 };

static void put(Pdf *p, const char *fmt, ...)
{
    char tmp[1024];
    va_list a; va_start(a, fmt); int n = vsnprintf(tmp, sizeof(tmp), fmt, a); va_end(a);
    if (n < 0) return;
    if (n >= (int)sizeof(tmp)) n = (int)sizeof(tmp) - 1;
    if (p->plen + (size_t)n + 1 > p->pcap) { p->pcap = (p->pcap + (size_t)n + 1) * 2; p->page = xrealloc(p->page, p->pcap); }
    memcpy(p->page + p->plen, tmp, (size_t)n);
    p->plen += (size_t)n;
}

// The text in Windows-1252, PDF-escaped. Letters it lacks are folded (ș → s) or become '?'.
static char *ansi(const wchar_t *s, int n)
{
    if (n < 0) n = (int)wcslen(s);
    char *out = xmalloc((size_t)n * 4 + 1);
    int k = 0;
    for (int i = 0; i < n; i++)
    {
        wchar_t c = s[i];
        char b[4]; BOOL bad = FALSE;
        int m = WideCharToMultiByte(1252, WC_NO_BEST_FIT_CHARS, &c, 1, b, 4, "?", &bad);
        if (bad || m != 1) { wchar_t f = fold_char(c); m = WideCharToMultiByte(1252, 0, &f, 1, b, 4, "?", NULL); if (m != 1) b[0] = '?'; }
        if (c == '\t') b[0] = ' ';
        if ((unsigned char)b[0] < 32) continue;
        if (b[0] == '(' || b[0] == ')' || b[0] == '\\') out[k++] = '\\';
        out[k++] = b[0];
    }
    out[k] = 0;
    return out;
}

double pdf_width(const wchar_t *s, int n, double size, int font)
{
    if (n < 0) n = (int)wcslen(s);
    double w = 0;
    for (int i = 0; i < n; i++)
    {
        if (font == PDF_MONO) { w += 600; continue; }
        wchar_t c = fold_char(s[i]);
        w += c >= 32 && c <= 126 ? HelvW[c - 32] : 556;
    }
    return w * size / 1000.0 * (font == PDF_BOLD ? 1.05 : 1.0);
}

static const char *font_name(int font) { return font == PDF_BOLD ? "F2" : font == PDF_MONO ? "F3" : "F1"; }

static void rgb(Pdf *p, COLORREF c, bool stroke)
{
    put(p, "%.3f %.3f %.3f %s\n", GetRValue(c) / 255.0, GetGValue(c) / 255.0, GetBValue(c) / 255.0, stroke ? "RG" : "rg");
}

void pdf_text(Pdf *p, double x, double y, const wchar_t *s, double size, int font, COLORREF color)
{
    char *a = ansi(s, -1);
    rgb(p, color, false);
    put(p, "BT /%s %.1f Tf %.2f %.2f Td (", font_name(font), size, x, PAGE_H - y);
    // long strings go in pieces (put's buffer)
    size_t n = strlen(a);
    for (size_t i = 0; i < n; i += 900) { char t[901]; size_t m = n - i < 900 ? n - i : 900; memcpy(t, a + i, m); t[m] = 0; put(p, "%s", t); }
    put(p, ") Tj ET\n");
    xfree(a);
}

void pdf_rect(Pdf *p, double x, double y, double w, double h, COLORREF fill)
{
    rgb(p, fill, false);
    put(p, "%.2f %.2f %.2f %.2f re f\n", x, PAGE_H - y - h, w, h);
}

void pdf_line(Pdf *p, double x1, double y1, double x2, double y2, double width, COLORREF color)
{
    rgb(p, color, true);
    put(p, "%.2f w %.2f %.2f m %.2f %.2f l S\n", width, x1, PAGE_H - y1, x2, PAGE_H - y2);
}

static void end_page(Pdf *p)
{
    if (!p->page) return;
    if (p->footer)
    {
        wchar_t f[300]; swprintf(f, 300, L"%hs  ·  page %d", p->footer, p->npages + 1);
        pdf_text(p, p->margin, PAGE_H - 24, f, 7.5, PDF_REGULAR, RGB(120, 126, 136));
    }
    p->pages = xrealloc(p->pages, ((size_t)p->npages + 1) * sizeof(char *));
    p->page_len = xrealloc(p->page_len, ((size_t)p->npages + 1) * sizeof(size_t));
    p->pages[p->npages] = p->page; p->page_len[p->npages] = p->plen; p->npages++;
    p->page = NULL; p->plen = p->pcap = 0;
}

void pdf_page(Pdf *p)
{
    end_page(p);
    p->pcap = 4096; p->page = xmalloc(p->pcap); p->plen = 0;
    p->y = p->margin;
}

Pdf *pdf_new(const char *footer)
{
    Pdf *p = xcalloc(1, sizeof(Pdf));
    p->margin = 48;
    p->footer = footer;
    pdf_page(p);
    return p;
}

double pdf_y(Pdf *p) { return p->y; }
double pdf_left(Pdf *p) { return p->margin; }
double pdf_right(Pdf *p) { return PAGE_W - p->margin; }

void pdf_need(Pdf *p, double h) { if (p->y + h > PAGE_H - p->margin) pdf_page(p); }
void pdf_space(Pdf *p, double h) { p->y += h; }
void pdf_move(Pdf *p, double y) { p->y = y; }

// A paragraph from x to the right margin, wrapped at spaces; lines in the text are kept.
void pdf_para(Pdf *p, double x, const wchar_t *s, double size, int font, COLORREF color)
{
    double maxw = pdf_right(p) - x, lh = size * 1.35;
    const wchar_t *line = s;
    while (*line)
    {
        const wchar_t *end = wcschr(line, '\n');
        int len = end ? (int)(end - line) : (int)wcslen(line);
        if (len > 0 && line[len - 1] == '\r') len--;
        int start = 0;
        do
        {
            // as many words as fit
            int fit = start, last_space = -1;
            double w = 0;
            while (fit < len)
            {
                double cw = pdf_width(line + fit, 1, size, font);
                if (w + cw > maxw && fit > start) break;
                if (line[fit] == ' ') last_space = fit;
                w += cw; fit++;
            }
            if (fit < len && last_space > start) fit = last_space + 1;
            pdf_need(p, lh);
            wchar_t *piece = wdupn(line + start, fit - start);
            pdf_text(p, x, p->y + size, piece, size, font, color);
            xfree(piece);
            p->y += lh;
            start = fit;
        } while (start < len);
        if (len == 0) { pdf_need(p, lh); p->y += lh; }
        if (!end) break;
        line = end + 1;
    }
}

void pdf_heading(Pdf *p, const wchar_t *s, double size)
{
    pdf_need(p, size * 3 + 60);   // a heading keeps a few lines of what follows
    p->y += size * 0.6;
    pdf_text(p, p->margin, p->y + size, s, size, PDF_BOLD, RGB(20, 93, 191));
    p->y += size * 1.5;
}

// A table row: cells at the x positions given (cols + 1 of them: the last is the right edge); cut to fit.
void pdf_row(Pdf *p, const double *xs, int cols, const wchar_t *const *cells, double size, int font, COLORREF band)
{
    double lh = size * 1.6;
    pdf_need(p, lh);
    if (band != (COLORREF)-1) pdf_rect(p, xs[0] - 3, p->y, xs[cols] - xs[0] + 6, lh, band);
    for (int c = 0; c < cols; c++)
    {
        const wchar_t *s = cells[c] ? cells[c] : L"";
        double room = xs[c + 1] - xs[c] - 6;
        int n = (int)wcslen(s);
        while (n > 0 && pdf_width(s, n, size, font) > room) n--;
        wchar_t *t = wdupn(s, n);
        if (n < (int)wcslen(s) && n > 1) t[n - 1] = L'…';
        pdf_text(p, xs[c], p->y + size * 1.15, t, size, font, RGB(27, 29, 33));
        xfree(t);
    }
    p->y += lh;
}

bool pdf_save(Pdf *p, const wchar_t *path, wchar_t *err, int errcap)
{
    end_page(p);
    // objects: 1 catalog, 2 pages, 3-5 fonts, then per page: the page and its content
    size_t cap = 1 << 16, len = 0;
    char *out = xmalloc(cap);
    int nobj = 5 + 2 * p->npages;
    size_t *off = xcalloc((size_t)nobj + 1, sizeof(size_t));
#define EMIT(...) do { char t_[512]; int n_ = snprintf(t_, sizeof(t_), __VA_ARGS__); if (len + (size_t)n_ + 1 > cap) { cap = (cap + (size_t)n_) * 2; out = xrealloc(out, cap); } memcpy(out + len, t_, (size_t)n_); len += (size_t)n_; } while (0)
    EMIT("%%PDF-1.4\n%%\xE2\xE3\xCF\xD3\n");
    off[1] = len; EMIT("1 0 obj << /Type /Catalog /Pages 2 0 R >> endobj\n");
    off[2] = len; EMIT("2 0 obj << /Type /Pages /Count %d /Kids [", p->npages);
    for (int i = 0; i < p->npages; i++) EMIT(" %d 0 R", 6 + 2 * i);
    EMIT(" ] >> endobj\n");
    const char *fonts[3] = { "Helvetica", "Helvetica-Bold", "Courier" };
    for (int f = 0; f < 3; f++) { off[3 + f] = len; EMIT("%d 0 obj << /Type /Font /Subtype /Type1 /BaseFont /%s /Encoding /WinAnsiEncoding >> endobj\n", 3 + f, fonts[f]); }
    for (int i = 0; i < p->npages; i++)
    {
        int po = 6 + 2 * i, co = po + 1;
        off[po] = len;
        EMIT("%d 0 obj << /Type /Page /Parent 2 0 R /MediaBox [0 0 595 842] /Resources << /Font << /F1 3 0 R /F2 4 0 R /F3 5 0 R >> >> /Contents %d 0 R >> endobj\n", po, co);
        off[co] = len;
        EMIT("%d 0 obj << /Length %zu >> stream\n", co, p->page_len[i]);
        if (len + p->page_len[i] + 64 > cap) { cap = (cap + p->page_len[i]) * 2; out = xrealloc(out, cap); }
        memcpy(out + len, p->pages[i], p->page_len[i]); len += p->page_len[i];
        EMIT("\nendstream endobj\n");
    }
    size_t xref = len;
    EMIT("xref\n0 %d\n0000000000 65535 f \n", nobj + 1);
    for (int i = 1; i <= nobj; i++) EMIT("%010zu 00000 n \n", off[i]);
    EMIT("trailer << /Size %d /Root 1 0 R >>\nstartxref\n%zu\n%%%%EOF\n", nobj + 1, xref);
#undef EMIT
    HANDLE f = CreateFileW(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    DWORD w = 0;
    bool ok = f != INVALID_HANDLE_VALUE && WriteFile(f, out, (DWORD)len, &w, NULL) && w == len;
    if (!ok) swprintf(err, errcap, L"Could not write %ls (error %lu).", path, GetLastError());
    if (f != INVALID_HANDLE_VALUE) CloseHandle(f);
    xfree(out); xfree(off);
    return ok;
}

void pdf_free(Pdf *p)
{
    if (!p) return;
    for (int i = 0; i < p->npages; i++) xfree(p->pages[i]);
    xfree(p->pages); xfree(p->page_len); xfree(p->page); xfree(p);
}

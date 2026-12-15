/* The toolbar's built-in button images (IDB_STD_*, IDB_VIEW_*, IDB_HIST_*),
 * drawn here as 16x16 pixel art and scaled to whatever bitmap size the
 * toolbar uses (24x24 for the "large" sets). */
#include "cc.h"

/* . background  k black  w white  g grey  d dark grey  y yellow  o olive
 * b blue  n navy  r red  m maroon  c cyan  t teal  e green  l lime */
static COLORREF pal(char c)
{
    switch (c) {
    case 'k': return RGB(0, 0, 0);
    case 'w': return RGB(255, 255, 255);
    case 'g': return RGB(192, 192, 192);
    case 'd': return RGB(128, 128, 128);
    case 'y': return RGB(255, 255, 0);
    case 'o': return RGB(128, 128, 0);
    case 'b': return RGB(0, 0, 255);
    case 'n': return RGB(0, 0, 128);
    case 'r': return RGB(255, 0, 0);
    case 'm': return RGB(128, 0, 0);
    case 'c': return RGB(0, 255, 255);
    case 't': return RGB(0, 128, 128);
    case 'e': return RGB(0, 128, 0);
    case 'l': return RGB(0, 255, 0);
    }
    return RGB(255, 0, 255);
}

typedef const char *ART[16];

static const ART std_art[15] = {
    /* STD_CUT */
    { "................", "....k.....k.....", "....k.....k.....", "....kk...kk.....", ".....k...k......",
      ".....kk.kk......", "......k.k.......", ".......k........", "......kmk.......", ".....mm.mm......",
      "...mmm...mmm....", "..m..m...m..m...", "..m..m...m..m...", "..m..m...m..m...", "...mm.....mm....",
      "................" },
    /* STD_COPY */
    { "................", "kkkkkk..........", "kwwwwkk.........", "kwkkwkwk........", "kwwwwkkkkkkk....",
      "kwkkkkwwwwwkk...", "kwwwwkwkkkwkwk..", "kwkkkkwwwwwkkkk.", "kwwwwkwkkkkkwwk.", "kkkkkkwwwwwwwwk.",
      ".....kwkkkkkkwk.", ".....kwwwwwwwwk.", ".....kwkkkkkkwk.", ".....kwwwwwwwwk.", ".....kkkkkkkkkk.",
      "................" },
    /* STD_PASTE */
    { ".....kkkk.......", ".kkkkyyyykkkk...", ".koookyyk.ook...", ".kookkkkkkook...", ".kooooooooook...",
      ".koooonnnnnnnnn.", ".koooonwwwwwwnnn", ".koooonwkkkkwnwn", ".koooonwwwwwwnnn", ".koooonwkkkkkwwn",
      ".koooonwwwwwwwwn", ".koooonwkkkkkkwn", ".kkkkknwwwwwwwwn", "......nnnnnnnnnn", "................",
      "................" },
    /* STD_UNDO */
    { "................", "................", "................", "....k...........", "...kk...........",
      "..kkkkkkkk......", ".kkkkkkkkkk.....", "..kkkkkkkkkk....", "...kk.....kk....", "....k......kk...",
      "...........kk...", "...........kk...", "..........kk....", ".........kk.....", "................",
      "................" },
    /* STD_REDOW */
    { "................", "................", "................", "...........k....", "...........kk...",
      "......kkkkkkkk..", ".....kkkkkkkkkk.", "....kkkkkkkkkk..", "....kk.....kk...", "...kk......k....",
      "...kk...........", "...kk...........", "....kk..........", ".....kk.........", "................",
      "................" },
    /* STD_DELETE */
    { "................", "................", "..rr.......rr...", "..rrr.....rrr...", "...rrr...rrr....",
      "....rrr.rrr.....", ".....rrrrr......", "......rrr.......", ".....rrrrr......", "....rrr.rrr.....",
      "...rrr...rrr....", "..rrr.....rrr...", "..rr.......rr...", "................", "................",
      "................" },
    /* STD_FILENEW */
    { "..kkkkkkkk......", "..kwwwwwwkk.....", "..kwwwwwwkwk....", "..kwwwwwwkkkk...", "..kwwwwwwwwwk...",
      "..kwwwwwwwwwk...", "..kwwwwwwwwwk...", "..kwwwwwwwwwk...", "..kwwwwwwwwwk...", "..kwwwwwwwwwk...",
      "..kwwwwwwwwwk...", "..kwwwwwwwwwk...", "..kwwwwwwwwwk...", "..kkkkkkkkkkk...", "................",
      "................" },
    /* STD_FILEOPEN */
    { "................", ".........kkk....", "........k...k.k.", ".............kk.", ".kkk........kkk.",
      "kyywykkkkkkk....", "kywywywywywk....", "kwywywywywyk....", "kywywykkkkkkkkkk", "kwywykoooooooook",
      "kywykoooooooook.", "kwykoooooooook..", "kykoooooooook...", "kkkkkkkkkkkk....", "................",
      "................" },
    /* STD_FILESAVE */
    { "................", ".kkkkkkkkkkkkkk.", ".ktkwwwwwwwwktk.", ".ktkwwwwwwwwkkk.", ".ktkwwwwwwwwktk.",
      ".ktkwwwwwwwwktk.", ".kttkkkkkkkkttk.", ".ktttttttttttttk", ".ktttkkkkkkkttk.", ".ktttkgggkddktk.",
      ".ktttkgggkddktk.", ".ktttkgggkddktk.", "..kkkkkkkkkkkkk.", "................", "................",
      "................" },
    /* STD_PRINTPRE */
    { "kkkkkkkk........", "kwwwwwwkk.......", "kwkkkkwkwk......", "kwwwwwwkkkk.....", "kwkkkkkkwwk.....",
      "kwwwwkkkkwk.....", "kwkkkcckkkk.....", "kwwwkcwwckk.....", "kwkkkcwwcck.....", "kwwwwkcckkkk....",
      "kwwwwwkkwkkkk...", "kkkkkkkkkk.kkk..", "............kkk.", ".............k..", "................",
      "................" },
    /* STD_PROPERTIES */
    { "................", "..kkkkkkkkkkk...", "..kwwwwwwwwwk...", "..kwrrwkkkkwk...", "..kwwwwwwwwwk...",
      "..kwrrwkkkkwk...", "..kwwwwwwwwwk...", "..kwrrwkkkkwk...", "..kwwwwwwwwwkk..", "..kwrrwkkkkwkdk.",
      "..kwwwwwwwwwkdk.", "..kkkkkkkkkkkdk.", "...kdddddddddk..", "....kkkkkkkkk...", "................",
      "................" },
    /* STD_HELP */
    { "................", ".k..............", ".kk.......nnnn..", ".kwk.....nn..nn.", ".kwwk.......nn..",
      ".kwwwk.....nn...", ".kwwwwk....nn...", ".kwwwwwk........", ".kwwkkkkk..nn...", ".kwk.kwk........",
      ".kk..kwk........", ".k....kwk.......", "......kwk.......", ".......k........", "................",
      "................" },
    /* STD_FIND */
    { "................", "..kkk....kkk....", "..knk....knk....", ".kkkkk..kkkkk...", ".knnnk..knnnk...",
      ".knnnkkkknnnk...", "kknnnkdkknnnkk..", "kbnnnnkknnnnbk..", "kbbnnnkknnnbbk..", "kbbnnnk.knnbbk..",
      "kbnnnnk.knnnbk..", "kkkkkkk.kkkkkk..", "................", "................", "................",
      "................" },
    /* STD_REPLACE */
    { "................", ".kkkkk..........", ".kwwwk....k.....", ".kwbwk....kk....", ".kwwwkkkkkkkk...",
      ".kkkkk....kk....", "..........k.....", "......kkkkk.....", "......kwwwk.....", "......kwrwk.....",
      "......kwwwk.....", "......kkkkk.....", "................", "................", "................",
      "................" },
    /* STD_PRINT */
    { "................", "....kkkkkkkk....", "....kwwwwwwk....", "....kwkkkkwk....", "....kwwwwwwk....",
      "..kkkkkkkkkkkk..", ".kggggggggggggk.", ".kwwwwwwwwwwwwk.", ".kgggggggggglek.", ".kddddddddddddk.",
      ".kkkkkkkkkkkkkk.", "..kwwwwwwwwwwk..", "..kkkkkkkkkkkk..", "................", "................",
      "................" },
};

static const ART view_art[12] = {
    /* VIEW_LARGEICONS */
    { "................", ".nnnnn...nnnnn..", ".nbcbn...nbcbn..", ".nbbbn...nbbbn..", ".nnnnn...nnnnn..",
      "................", ".kk.kk...kk.kk..", "................", ".nnnnn...nnnnn..", ".nbcbn...nbcbn..",
      ".nbbbn...nbbbn..", ".nnnnn...nnnnn..", "................", ".kk.kk...kk.kk..", "................",
      "................" },
    /* VIEW_SMALLICONS */
    { "................", ".nn.kkk..nn.kkk.", ".nn......nn.....", "................", ".nn.kkk..nn.kkk.",
      ".nn......nn.....", "................", ".nn.kkk..nn.kkk.", ".nn......nn.....", "................",
      ".nn.kkk..nn.kkk.", ".nn......nn.....", "................", "................", "................",
      "................" },
    /* VIEW_LIST */
    { "................", ".nn.kkkk........", ".nn.............", ".nn.kkkk........", ".nn.............",
      ".nn.kkkk........", ".nn.............", "................", "........nn.kkkk.", "........nn......",
      "........nn.kkkk.", "........nn......", "................", "................", "................",
      "................" },
    /* VIEW_DETAILS */
    { "................", "kkkkkkkkkkkkkkkk", "................", ".nn.kkkkk.kk.kkk", ".nn.............",
      ".nn.kkkkk.kk.kkk", ".nn.............", ".nn.kkkkk.kk.kkk", ".nn.............", ".nn.kkkkk.kk.kkk",
      ".nn.............", "................", "................", "................", "................",
      "................" },
    /* VIEW_SORTNAME */
    { "................", "..k.......k.....", ".k.k......k.....", ".kkk......k.....", ".k.k......k.....",
      "..........k.....", ".kkk......k.....", "...k....kkkkk...", "..k......kkk....", ".kkk......k.....",
      "................", "................", "................", "................", "................",
      "................" },
    /* VIEW_SORTSIZE */
    { "................", ".kk.......k.....", ".kk.......k.....", "..........k.....", ".kkkk.....k.....",
      ".kkkk.....k.....", "..........k.....", ".kkkkkk.kkkkk...", ".kkkkkk..kkk....", "..........k.....",
      "................", "................", "................", "................", "................",
      "................" },
    /* VIEW_SORTDATE */
    { "................", ".kkkkkkk..k.....", ".krrrrrk..k.....", ".kwkwkwk..k.....", ".kkkkkkk..k.....",
      ".kwkwkwk..k.....", ".kkkkkkk..k.....", "........kkkkk...", ".........kkk....", "..........k.....",
      "................", "................", "................", "................", "................",
      "................" },
    /* VIEW_SORTTYPE */
    { "................", ".kkk......k.....", ".kyk......k.....", ".kkk......k.....", "..........k.....",
      ".kkk......k.....", ".kbk......k.....", ".kkk....kkkkk...", ".........kkk....", "..........k.....",
      "................", "................", "................", "................", "................",
      "................" },
    /* VIEW_PARENTFOLDER */
    { "................", ".....kkkkk......", "....kyyyyyk.....", "...kkkkkkkkkkk..", "...kyyyyyyyyyok.",
      "...kyyyykyyyyok.", "...kyyykkkyyyok.", "...kyykkkkkyyok.", "...kyyyykyyyyok.", "...kyyyykkkkyok.",
      "...kyyyyyyyyyok.", "...kkkkkkkkkkkk.", "................", "................", "................",
      "................" },
    /* VIEW_NETCONNECT */
    { "................", "..kkkkkkkkkkk...", "..kgggggggggk...", "..kgggggggegk...", "..kdddddddddk...",
      "..kkkkkkkkkkk...", "......k.........", "......k.........", "..kkkkkkkkkkk...", "......k.........",
      "......k.........", "......k.........", "................", "................", "................",
      "................" },
    /* VIEW_NETDISCONNECT */
    { "................", "..kkkkkkkkkkk...", "..kgggggggggk...", "..kgggggggegk...", "..kdddddddddk...",
      "..kkkkkkkkkkk...", "......k.........", "......k..r...r..", "..kkkkkkkk.r.r..", "......k.....r...",
      "......k....r.r..", "......k...r...r.", "................", "................", "................",
      "................" },
    /* VIEW_NEWFOLDER */
    { "..........y.....", "........y.y.y...", ".........yyy....", ".....kkkkyyyy...", "....kyyyyyyy.y..",
      "...kkkkkkkkykk..", "...kyyyyyyyyyok.", "...kyyyyyyyyyok.", "...kyyyyyyyyyok.", "...kyyyyyyyyyok.",
      "...kyyyyyyyyyok.", "...kkkkkkkkkkkk.", "................", "................", "................",
      "................" },
};

static const ART hist_art[5] = {
    /* HIST_BACK */
    { "................", "................", "......k.........", ".....kk.........", "....klk.........",
      "...kllkkkkkkkk..", "..klllllllllek..", ".klllllllllllek.", "..klllllllllek..", "...kllkkkkkkkk..",
      "....klk.........", ".....kk.........", "......k.........", "................", "................",
      "................" },
    /* HIST_FORWARD */
    { "................", "................", ".........k......", ".........kk.....", ".........klk....",
      "..kkkkkkkkllk...", "..kelllllllllk..", ".kelllllllllllk.", "..kelllllllllk..", "..kkkkkkkkllk...",
      ".........klk....", ".........kk.....", ".........k......", "................", "................",
      "................" },
    /* HIST_FAVORITES */
    { "................", ".....kkkkk......", "....kyyyyyk.....", "...kkkkkkkkkkk..", "...kyyyyyyyyyok.",
      "...kyyyyryyyyok.", "...kyyyrrryyyok.", "...kyrrrrrrryok.", "...kyyyrrryyyok.", "...kyyryyyryyok.",
      "...kyyyyyyyyyok.", "...kkkkkkkkkkkk.", "................", "................", "................",
      "................" },
    /* HIST_ADDTOFAVORITES */
    { "................", ".....kkkkk......", "....kyyyyyk.....", "...kkkkkkkkkkk..", "...kyyyyyyyyyok.",
      "...kyyyyryyyyok.", "...kyyyrrryyyok.", "...kyrrrrrrryok.", "...kyyyrrryyyok.", "...kyyryyyrkkkk.",
      "...kyyyyyyyykek.", "...kkkkkkkkkeeek", "............kek.", "............kkk.", "................",
      "................" },
    /* HIST_VIEWTREE */
    { "................", ".kkkk...........", ".kyyk...........", ".kkkk...........", "..k.............",
      "..k...kkkk......", "..kkkkkyyk......", "..k...kkkk......", "..k.............", "..k...kkkk......",
      "..kkkkkyyk......", "......kkkk......", "................", "................", "................",
      "................" },
};

/* append the images of one standard set to an image list at its icon size; -1 if unknown */
int cc_std_images(int id, HIMAGELIST il)
{
    const ART *art;
    int n;
    switch (id) {
    case IDB_STD_SMALL_COLOR:
    case IDB_STD_LARGE_COLOR:
        art = std_art;
        n = 15;
        break;
    case IDB_VIEW_SMALL_COLOR:
    case IDB_VIEW_LARGE_COLOR:
        art = view_art;
        n = 12;
        break;
    case IDB_HIST_SMALL_COLOR:
    case IDB_HIST_LARGE_COLOR:
        art = hist_art;
        n = 5;
        break;
    default:
        return -1;
    }
    int cx, cy;
    if (!ImageList_GetIconSize(il, &cx, &cy))
        return -1;
    BITMAPINFO bi;
    memset(&bi, 0, sizeof bi);
    bi.bmiHeader.biSize = sizeof bi.bmiHeader;
    bi.bmiHeader.biWidth = n * cx;
    bi.bmiHeader.biHeight = -cy;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    DWORD *px;
    HDC dc = GetDC(NULL);
    HBITMAP b = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, (void **)&px, NULL, 0);
    ReleaseDC(NULL, dc);
    if (!b)
        return -1;
    /* scale each 16x16 picture to cx*cy, centred, nearest neighbour */
    int s = CC_MIN(cx, cy) >= 16 ? CC_MIN(cx, cy) : CC_MIN(cx, cy);
    int ox = (cx - s) / 2, oy = (cy - s) / 2;
    for (int i = 0; i < n; i++)
        for (int y = 0; y < cy; y++)
            for (int x = 0; x < cx; x++) {
                COLORREF c = RGB(255, 0, 255);
                int sx = x - ox, sy = y - oy;
                if (sx >= 0 && sy >= 0 && sx < s && sy < s)
                    c = pal(art[i][sy * 16 / s][sx * 16 / s]);
                px[y * n * cx + i * cx + x] = (GetRValue(c) << 16) | (GetGValue(c) << 8) | GetBValue(c);
            }
    int r = ImageList_AddMasked(il, b, RGB(255, 0, 255));
    DeleteObject(b);
    return r;
}

int cc_std_count(int id)
{
    switch (id) {
    case IDB_STD_SMALL_COLOR:
    case IDB_STD_LARGE_COLOR:
        return 15;
    case IDB_VIEW_SMALL_COLOR:
    case IDB_VIEW_LARGE_COLOR:
        return 12;
    case IDB_HIST_SMALL_COLOR:
    case IDB_HIST_LARGE_COLOR:
        return 5;
    }
    return 0;
}

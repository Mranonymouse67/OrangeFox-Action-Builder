#pragma once
class twrpTruetype {
public:
    static int gr_ttf_measureEx(const char *s, void *font);
    static int gr_ttf_getMaxFontHeight(void *font);
};

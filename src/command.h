#ifndef SPECTRUM_COMMAND_H
#define SPECTRUM_COMMAND_H
#include "output.h"

typedef struct {
    bool help;
    unsigned frames;
    int exposure;
    const wchar_t *serial, *calibration, *csv;
} Options;
bool command_parse(Options *options, int argc, wchar_t **argv);
int command_capture(const Options *options);
void command_message(const wchar_t *message);
bool command_calibration(Calibration *out, const wchar_t *model, const wchar_t *serial, const wchar_t *path);
#endif

#include <ghostty/vt.h>
#include <stddef.h>
#include <stdlib.h>

void *uvt_new(unsigned short cols, unsigned short rows) {
    GhosttyTerminal terminal = NULL;
    if (ghostty_terminal_new(NULL, &terminal, cols, rows) != GHOSTTY_SUCCESS) {
        return NULL;
    }
    size_t max_lines = 4000;
    ghostty_terminal_set(terminal, GHOSTTY_TERMINAL_OPT_SCROLLBACK_MAX_LINES,
                         &max_lines);
    return terminal;
}

void uvt_free(void *terminal) {
    ghostty_terminal_free((GhosttyTerminal)terminal);
}

void uvt_write(void *terminal, const unsigned char *data, size_t len) {
    ghostty_terminal_vt_write((GhosttyTerminal)terminal, data, len);
}

unsigned char *uvt_recent(void *terminal, size_t max_rows, size_t *out_len) {
    *out_len = 0;

    size_t total = 0;
    unsigned short cols = 0;
    if (ghostty_terminal_get((GhosttyTerminal)terminal,
                             GHOSTTY_TERMINAL_DATA_TOTAL_ROWS, &total) !=
            GHOSTTY_SUCCESS ||
        ghostty_terminal_get((GhosttyTerminal)terminal,
                             GHOSTTY_TERMINAL_DATA_COLS, &cols) !=
            GHOSTTY_SUCCESS ||
        total == 0 || cols == 0) {
        return NULL;
    }

    GhosttyFormatterTerminalOptions options =
        GHOSTTY_INIT_SIZED(GhosttyFormatterTerminalOptions);
    options.emit = GHOSTTY_FORMATTER_FORMAT_PLAIN;
    options.unwrap = true;
    options.trim = true;

    GhosttySelection selection;
    if (max_rows > 0) {
        size_t rows = max_rows < total ? max_rows : total;
        GhosttyPoint start = {0};
        start.tag = GHOSTTY_POINT_TAG_SCREEN;
        start.value.coordinate.x = 0;
        start.value.coordinate.y = (uint32_t)(total - rows);

        GhosttyPoint end = {0};
        end.tag = GHOSTTY_POINT_TAG_SCREEN;
        end.value.coordinate.x = (unsigned short)(cols - 1);
        end.value.coordinate.y = (uint32_t)(total - 1);

        selection.size = sizeof(selection);
        if (ghostty_terminal_grid_ref((GhosttyTerminal)terminal, start,
                                      &selection.start) == GHOSTTY_SUCCESS &&
            ghostty_terminal_grid_ref((GhosttyTerminal)terminal, end,
                                      &selection.end) == GHOSTTY_SUCCESS) {
            selection.rectangle = false;
            options.selection = &selection;
        }
    }

    GhosttyFormatter formatter = NULL;
    if (ghostty_formatter_terminal_new(NULL, &formatter,
                                       (GhosttyTerminal)terminal,
                                       options) != GHOSTTY_SUCCESS) {
        return NULL;
    }

    unsigned char *buf = NULL;
    size_t len = 0;
    GhosttyResult result =
        ghostty_formatter_format_alloc(formatter, NULL, &buf, &len);
    ghostty_formatter_free(formatter);
    if (result != GHOSTTY_SUCCESS) {
        return NULL;
    }
    *out_len = len;
    return buf;
}

void uvt_free_text(unsigned char *text, size_t len) {
    ghostty_free(NULL, text, len);
}

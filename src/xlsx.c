#include "xlsx.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { MAX_ENTRIES = 6 };
typedef struct {
    const char *name;
    uint32_t offset, crc, size;
} Part;

struct SpectrumWorkbook {
    FILE *zip, *details;
    uint32_t crc_table[256], crc;
    Part parts[MAX_ENTRIES];
    unsigned count, rows;
    bool failed;
};

static void bytes(SpectrumWorkbook *book, const void *src, size_t size)
{
    if (!book->failed && fwrite(src, 1, size, book->zip) != size) book->failed = true;
}

static void u16(SpectrumWorkbook *book, unsigned value)
{
    unsigned char data[] = {(unsigned char)value, (unsigned char)(value >> 8)};
    bytes(book, data, sizeof(data));
}

static void u32(SpectrumWorkbook *book, uint32_t value)
{
    u16(book, value & 0xffffu);
    u16(book, value >> 16);
}

static uint32_t offset(SpectrumWorkbook *book)
{
    __int64 pos = _ftelli64(book->zip);
    if (pos < 0 || pos > UINT32_MAX) book->failed = true;
    return book->failed ? 0 : (uint32_t)pos;
}

static void seek(SpectrumWorkbook *book, uint32_t pos)
{
    if (_fseeki64(book->zip, pos, SEEK_SET)) book->failed = true;
}

static void xml(SpectrumWorkbook *book, const char *data, size_t size)
{
    bytes(book, data, size);
    if (book->failed) return;
    Part *part = &book->parts[book->count - 1];
    if (size > UINT32_MAX - part->size) {
        book->failed = true;
        return;
    }
    part->size += (uint32_t)size;
    for (size_t i = 0; i < size; ++i)
        book->crc = (book->crc >> 8) ^ book->crc_table[(book->crc ^ (unsigned char)data[i]) & 0xffu];
}

static void tag(SpectrumWorkbook *book, const char *value)
{
    xml(book, value, strlen(value));
}

static void begin_part(SpectrumWorkbook *book, const char *name)
{
    Part *part = &book->parts[book->count++];
    part->name = name;
    part->offset = offset(book);
    book->crc = UINT32_MAX;
    u32(book, 0x04034b50);
    u16(book, 20);
    u16(book, 0); /* Flags, method 0 (STORE), time, DOS date. */
    u16(book, 0);
    u16(book, 0);
    u16(book, 33);
    u32(book, 0); /* CRC and sizes are filled after the part is streamed. */
    u32(book, 0);
    u32(book, 0);
    u16(book, (unsigned)strlen(name));
    u16(book, 0);
    bytes(book, name, strlen(name));
}

static void end_part(SpectrumWorkbook *book)
{
    Part *part = &book->parts[book->count - 1];
    uint32_t end = offset(book);
    if (book->failed) return;
    part->crc = ~book->crc;
    seek(book, part->offset + 14);
    u32(book, part->crc);
    u32(book, part->size);
    u32(book, part->size);
    seek(book, end);
}

static void fixed_part(SpectrumWorkbook *book, const char *name, const char *content)
{
    begin_part(book, name);
    tag(book, content);
    end_part(book);
}

static void finish_zip(SpectrumWorkbook *book)
{
    uint32_t first = offset(book);
    for (unsigned i = 0; i < book->count; ++i) {
        const Part *part = &book->parts[i];
        u32(book, 0x02014b50);
        u16(book, 20);
        u16(book, 20);
        u16(book, 0);
        u16(book, 0);
        u16(book, 0);
        u16(book, 33);
        u32(book, part->crc);
        u32(book, part->size);
        u32(book, part->size);
        u16(book, (unsigned)strlen(part->name));
        u16(book, 0);
        u16(book, 0);
        u16(book, 0);
        u16(book, 0);
        u32(book, 0);
        u32(book, part->offset);
        bytes(book, part->name, strlen(part->name));
    }
    uint32_t size = offset(book) - first;
    u32(book, 0x06054b50);
    u16(book, 0);
    u16(book, 0);
    u16(book, book->count);
    u16(book, book->count);
    u32(book, size);
    u32(book, first);
    u16(book, 0);
}

#define SHEET "<worksheet xmlns=\"http://schemas.openxmlformats.org/spreadsheetml/2006/main\">"
#define CELL_TEXT_START "<c t=\"inlineStr\"><is><t>"
#define CELL_TEXT_END "</t></is></c>"
#define TEXT_CELL(s) CELL_TEXT_START s CELL_TEXT_END

SpectrumWorkbook *xlsx_open(const wchar_t *path, const Calibration *cal)
{
    SpectrumWorkbook *book = calloc(1, sizeof(*book));
    if (!book) return NULL;
    if (_wfopen_s(&book->zip, path, L"wbx")) {
        free(book);
        return NULL;
    }
    if (tmpfile_s(&book->details)) {
        fclose(book->zip);
        DeleteFileW(path);
        free(book);
        return NULL;
    }
    setvbuf(book->zip, NULL, _IOFBF, 128 * 1024);
    for (unsigned i = 0; i < 256; ++i) {
        uint32_t value = i;
        for (int bit = 0; bit < 8; ++bit) value = (value >> 1) ^ ((value & 1) ? 0xedb88320u : 0);
        book->crc_table[i] = value;
    }
    fixed_part(book, "[Content_Types].xml",
        "<Types xmlns=\"http://schemas.openxmlformats.org/package/2006/content-types\">"
        "<Default Extension=\"rels\" ContentType=\"application/vnd.openxmlformats-package.relationships+xml\"/>"
        "<Default Extension=\"xml\" ContentType=\"application/xml\"/>"
        "<Override PartName=\"/xl/workbook.xml\" ContentType=\"application/vnd.openxmlformats-officedocument.spreadsheetml.sheet.main+xml\"/>"
        "<Override PartName=\"/xl/worksheets/sheet1.xml\" ContentType=\"application/vnd.openxmlformats-officedocument.spreadsheetml.worksheet+xml\"/>"
        "<Override PartName=\"/xl/worksheets/sheet2.xml\" ContentType=\"application/vnd.openxmlformats-officedocument.spreadsheetml.worksheet+xml\"/></Types>");
    fixed_part(book, "_rels/.rels",
        "<Relationships xmlns=\"http://schemas.openxmlformats.org/package/2006/relationships\">"
        "<Relationship Id=\"rId1\" Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/officeDocument\" Target=\"xl/workbook.xml\"/></Relationships>");
    fixed_part(book, "xl/workbook.xml",
        "<workbook xmlns=\"http://schemas.openxmlformats.org/spreadsheetml/2006/main\" "
        "xmlns:r=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships\">"
        "<bookViews><workbookView activeTab=\"0\"/></bookViews><sheets>"
        "<sheet name=\"光谱\" sheetId=\"1\" r:id=\"rId1\"/><sheet name=\"帧信息\" sheetId=\"2\" r:id=\"rId2\"/></sheets></workbook>");
    fixed_part(book, "xl/_rels/workbook.xml.rels",
        "<Relationships xmlns=\"http://schemas.openxmlformats.org/package/2006/relationships\">"
        "<Relationship Id=\"rId1\" Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/worksheet\" Target=\"worksheets/sheet1.xml\"/>"
        "<Relationship Id=\"rId2\" Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/worksheet\" Target=\"worksheets/sheet2.xml\"/></Relationships>");
    begin_part(book, "xl/worksheets/sheet1.xml");
    tag(book, SHEET "<sheetViews><sheetView workbookViewId=\"0\"><pane xSplit=\"1\" ySplit=\"3\" topLeftCell=\"B4\" activePane=\"bottomRight\" state=\"frozen\"/></sheetView></sheetViews>"
        "<cols><col min=\"1\" max=\"1\" width=\"36\" customWidth=\"1\"/></cols><sheetData><row>" TEXT_CELL("项目 / 采样位置"));
    char cell[90];
    for (unsigned i = 1; i <= CCD_POINTS; ++i) {
        sprintf_s(cell, sizeof(cell), TEXT_CELL("采样点 %u"), i);
        tag(book, cell);
    }
    tag(book, "</row><row>" TEXT_CELL("像素编号"));
    for (unsigned i = 1; i <= CCD_POINTS; ++i) {
        sprintf_s(cell, sizeof(cell), "<c><v>%u</v></c>", i);
        tag(book, cell);
    }
    tag(book, "</row><row>" TEXT_CELL("波长 (nm)"));
    for (int i = 0; cal && cal->valid && i < CCD_POINTS; ++i) {
        sprintf_s(cell, sizeof(cell), "<c><v>%.17g</v></c>", cal->nm[i]);
        tag(book, cell);
    }
    tag(book, "</row>");
    if (book->failed) {
        fclose(book->details);
        fclose(book->zip);
        DeleteFileW(path);
        free(book);
        return NULL;
    }
    return book;
}

static void xml_identity(FILE *out, const wchar_t *value)
{
    char utf8[128];
    if (!WideCharToMultiByte(CP_UTF8, 0, value, -1, utf8, sizeof(utf8), NULL, NULL)) return;
    for (const char *c = utf8; *c; ++c) {
        if (*c == '&') fputs("&amp;", out);
        else if (*c == '<') fputs("&lt;", out);
        else if (*c == '>') fputs("&gt;", out);
        else fputc((unsigned char)*c, out);
    }
}

bool xlsx_frame(SpectrumWorkbook *book, const CameraView *frame, const char *timestamp)
{
    /* Leave room for metadata and the central directory within Excel's ZIP32
       container and per-sheet row limits. Finish existing data at the limit. */
    if (book->rows >= 1048573 || offset(book) > 3750000000u || book->failed) return false;
    ++book->rows;
    char cell[130];
    sprintf_s(cell, sizeof(cell), "<row>" TEXT_CELL("第 %llu 帧 · %.12s"), frame->frame_count, timestamp + 11);
    tag(book, cell);
    for (int i = 0; i < CCD_POINTS; ++i) {
        sprintf_s(cell, sizeof(cell), "<c><v>%u</v></c>", (unsigned)frame->samples[i]);
        tag(book, cell);
    }
    tag(book, "</row>");
    FILE *info = book->details;
    fprintf(info, "<row><c><v>%llu</v></c>" TEXT_CELL("%s")
                  "<c><v>%.1f</v></c><c><v>%u</v></c><c><v>%u</v></c>" CELL_TEXT_START,
            frame->frame_count, timestamp, frame->frame_exposure_us / 1000.0,
            frame->full_scale, (unsigned)frame->saturated);
    xml_identity(info, frame->model);
    fputs(CELL_TEXT_END CELL_TEXT_START, info);
    xml_identity(info, frame->serial);
    fprintf(info, CELL_TEXT_END TEXT_CELL("%s") "</row>", frame->simulated ? "模拟" : "真机");
    if (ferror(info)) book->failed = true;
    return !book->failed;
}

bool xlsx_close(SpectrumWorkbook *book)
{
    tag(book, "</sheetData></worksheet>");
    end_part(book);
    begin_part(book, "xl/worksheets/sheet2.xml");
    tag(book, SHEET "<cols><col min=\"2\" max=\"2\" width=\"33\" customWidth=\"1\"/></cols>"
        "<sheetData><row>" TEXT_CELL("帧号") TEXT_CELL("采集时间") TEXT_CELL("曝光 (ms)")
        TEXT_CELL("满量程点数") TEXT_CELL("SDK 饱和") TEXT_CELL("型号") TEXT_CELL("序列号") TEXT_CELL("来源") "</row>");
    if (fseek(book->details, 0, SEEK_SET)) book->failed = true;
    char buffer[32768];
    size_t size;
    while (!book->failed && (size = fread(buffer, 1, sizeof(buffer), book->details)) != 0) xml(book, buffer, size);
    if (ferror(book->details)) book->failed = true;
    if (fclose(book->details)) book->failed = true;
    tag(book, "</sheetData></worksheet>");
    end_part(book);
    finish_zip(book);
    bool success = !book->failed;
    if (fclose(book->zip)) success = false;
    free(book);
    return success;
}

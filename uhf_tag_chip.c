#include "uhf_tag_chip.h"

#define UHF_TID_CLASS_GEN2 0xE2
// MDID is bits 0x0B-0x13 of the TID; the 3 bits above it are XTID/security/file flags
#define UHF_TID_MDID_MASK 0x1FF

typedef struct {
    uint16_t mdid;
    const char* name;
} UHFTagVendor;

typedef struct {
    uint16_t mdid;
    uint16_t tmn;
    const char* name;
} UHFTagModel;

// Mask designer IDs assigned by GS1 (partial list)
static const UHFTagVendor uhf_tag_vendors[] = {
    {0x001, "Impinj"},
    {0x002, "TI"},
    {0x003, "Alien"},
    {0x004, "Intelleflex"},
    {0x005, "Atmel"},
    {0x006, "NXP"},
    {0x007, "ST"},
    {0x008, "EP Micro"},
    {0x009, "Motorola"},
    {0x00B, "EM Micro"},
    {0x00C, "Renesas"},
    {0x00F, "Quanray"},
    {0x010, "Fujitsu"},
    {0x017, "Tego"},
    {0x018, "Ceitec"},
    {0x01A, "TransCore"},
    {0x01C, "Invengo"},
    {0x01D, "Kiloway"},
};

// Common chip models (partial list; unknown models show as their number)
static const UHFTagModel uhf_tag_models[] = {
    {0x001, 0x100, "Monza 4D"},
    {0x001, 0x104, "Monza 4U"},
    {0x001, 0x105, "Monza 4QT"},
    {0x001, 0x10C, "Monza 4E"},
    {0x001, 0x130, "Monza 5"},
    {0x001, 0x160, "Monza R6"},
    {0x001, 0x170, "Monza R6-P"},
    {0x001, 0x190, "M730"},
    {0x001, 0x191, "M750"},
    {0x003, 0x412, "Higgs-3"},
    {0x003, 0x414, "Higgs-4"},
    {0x003, 0x821, "Higgs-9"},
    {0x006, 0x890, "UCODE 7"},
    {0x006, 0x894, "UCODE 8"},
    {0x006, 0x915, "UCODE 9"},
};

bool uhf_tag_get_chip(UHFTag* uhf_tag, UHFTagChip* chip) {
    const uint8_t* tid = uhf_tag_get_tid(uhf_tag);
    if(uhf_tag_get_tid_size(uhf_tag) < 4 || tid[0] != UHF_TID_CLASS_GEN2) return false;

    chip->mdid = (((uint16_t)tid[1] << 4) | (tid[2] >> 4)) & UHF_TID_MDID_MASK;
    chip->tmn = ((uint16_t)(tid[2] & 0x0F) << 8) | tid[3];
    chip->vendor = NULL;
    chip->model = NULL;

    for(size_t i = 0; i < sizeof(uhf_tag_vendors) / sizeof(uhf_tag_vendors[0]); i++) {
        if(uhf_tag_vendors[i].mdid == chip->mdid) {
            chip->vendor = uhf_tag_vendors[i].name;
            break;
        }
    }
    for(size_t i = 0; i < sizeof(uhf_tag_models) / sizeof(uhf_tag_models[0]); i++) {
        if(uhf_tag_models[i].mdid == chip->mdid && uhf_tag_models[i].tmn == chip->tmn) {
            chip->model = uhf_tag_models[i].name;
            break;
        }
    }
    return true;
}

const char* uhf_tag_chip_short_name(const UHFTagChip* chip) {
    return chip->model ? chip->model : chip->vendor;
}

#pragma once

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

// The PC word's EPC length field is 5 bits of words: at most 31 words.
#define UHF_EPC_MAX_BYTES 62
// TID/User banks are probed up to 64 words by the reader.
#define UHF_BANK_MAX_BYTES 128
// Kill and access passwords are 32 bits each.
#define UHF_PASSWORD_BYTES 4

// Gen2 memory banks, as numbered on the air interface
typedef enum {
    ReservedBank,
    EPCBank,
    TIDBank,
    UserBank
} BankType;

// A tag's identity as returned by an inventory round: PC, EPC and its CRC.
typedef struct {
    uint16_t pc;
    uint16_t crc;
    uint8_t size; // EPC length in bytes
    uint8_t data[UHF_EPC_MAX_BYTES];
} UHFEpc;

// Reserved bank: kill password (words 0-1) then access password (words 2-3)
typedef struct {
    bool valid; // false when the bank is locked or was not read
    uint8_t kill_password[UHF_PASSWORD_BYTES];
    uint8_t access_password[UHF_PASSWORD_BYTES];
} UHFReservedBank;

typedef struct {
    size_t size;
    uint8_t data[UHF_BANK_MAX_BYTES];
} UHFBank;

// EPC Gen2 tag with all memory banks, in a single allocation
typedef struct {
    UHFEpc epc;
    UHFReservedBank reserved;
    UHFBank tid;
    UHFBank user;
} UHFTag;

// Shared slot for the "current" tag, owned by the app and used by worker and device
typedef struct UHFTagWrapper {
    UHFTag* uhf_tag;
} UHFTagWrapper;

UHFTagWrapper* uhf_tag_wrapper_alloc();
void uhf_tag_wrapper_set_tag(UHFTagWrapper* uhf_tag_wrapper, UHFTag* uhf_tag);
void uhf_tag_wrapper_free(UHFTagWrapper* uhf_tag_wrapper);

UHFTag* uhf_tag_alloc();
void uhf_tag_reset(UHFTag* uhf_tag);
void uhf_tag_free(UHFTag* uhf_tag);

bool uhf_epc_equal(const UHFEpc* a, const UHFEpc* b);

void uhf_tag_set_epc_id(UHFTag* uhf_tag, const UHFEpc* epc);
void uhf_tag_set_kill_pwd(UHFTag* uhf_tag, const uint8_t* data_in);
void uhf_tag_set_access_pwd(UHFTag* uhf_tag, const uint8_t* data_in);
void uhf_tag_set_reserved_valid(UHFTag* uhf_tag, bool valid);
void uhf_tag_set_epc_pc(UHFTag* uhf_tag, uint16_t pc);
void uhf_tag_set_epc_crc(UHFTag* uhf_tag, uint16_t crc);
void uhf_tag_set_epc(UHFTag* uhf_tag, const uint8_t* data_in, size_t size);
void uhf_tag_set_epc_size(UHFTag* uhf_tag, size_t size);
void uhf_tag_set_tid(UHFTag* uhf_tag, const uint8_t* data_in, size_t size);
void uhf_tag_set_tid_size(UHFTag* uhf_tag, size_t size);
void uhf_tag_set_user(UHFTag* uhf_tag, const uint8_t* data_in, size_t size);
void uhf_tag_set_user_size(UHFTag* uhf_tag, size_t size);

const UHFEpc* uhf_tag_get_epc_id(UHFTag* uhf_tag);
uint8_t* uhf_tag_get_kill_pwd(UHFTag* uhf_tag);
uint8_t* uhf_tag_get_access_pwd(UHFTag* uhf_tag);
bool uhf_tag_is_reserved_valid(UHFTag* uhf_tag);
uint8_t* uhf_tag_get_epc(UHFTag* uhf_tag);
uint16_t uhf_tag_get_epc_pc(UHFTag* uhf_tag);
uint16_t uhf_tag_get_epc_crc(UHFTag* uhf_tag);
size_t uhf_tag_get_epc_size(UHFTag* uhf_tag);
uint8_t* uhf_tag_get_tid(UHFTag* uhf_tag);
size_t uhf_tag_get_tid_size(UHFTag* uhf_tag);
uint8_t* uhf_tag_get_user(UHFTag* uhf_tag);
size_t uhf_tag_get_user_size(UHFTag* uhf_tag);

#pragma once
#include <furi_hal.h>
// #include <expansion/expansion.h>
#include <stdint.h>
#include <stdbool.h>
#include "uhf_buffer.h"

#define UHF_UART_RX_BUFFER_SIZE   250
// #define UHF_UART_WORKER_STACK_SIZE 1 * 1024
#define UHF_UART_DEFAULT_BAUDRATE 115200
// Measured at 384000 baud: without it 1 command in 100 got lost, with 200 to 500 us none of
// 14000, and with 1 ms it was again 1 in 100
#define UHF_UART_SEND_PAUSE_US    300
#define UHF_UART_FRAME_START      0xBB
#define UHF_UART_FRAME_END        0x7E

typedef void (*CallbackFunction)(uint8_t* data, void* ctx);

typedef enum {
    UHFUartWorkerWaitingDataFlag = 1 << 0,
    UHFUartWorkerExitingFlag = 1 << 2,
} UHFUartWorkerEventFlag;

typedef struct {
    FuriHalBus bus;
    FuriHalSerialHandle* handle;
    FuriStreamBuffer* rx_stream;
    // FuriThread *thread;
    CallbackFunction callback;
    Buffer* buffer;
    uint32_t baudrate;
    void* ctx;
} UHFUart;

int32_t uhf_uart_worker_callback(void* ctx);

UHFUart* uhf_uart_alloc();
void uhf_uart_free(UHFUart* uart);
void uhf_uart_send(UHFUart* uart, const uint8_t* data, size_t size);
void uhf_uart_send_wait(UHFUart* uart, const uint8_t* data, size_t size);
void uhf_uart_set_receive_byte_callback(
    UHFUart* uart,
    FuriHalSerialAsyncRxCallback callback,
    void* ctx,
    bool report_errors);
void uhf_uart_set_baudrate(UHFUart* uart, uint32_t baudrate);

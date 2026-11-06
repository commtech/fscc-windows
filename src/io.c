/*
Copyright 2023 Commtech, Inc.

Permission is hereby granted, free of charge, to any person obtaining a copy 
of this software and associated documentation files (the "Software"), to deal 
in the Software without restriction, including without limitation the rights 
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell 
copies of the Software, and to permit persons to whom the Software is 
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in 
all copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR 
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY, 
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE 
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER 
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM, 
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN 
THE SOFTWARE.
*/

#include "port.h"
#include "io.h"
#include "public.h"
#include "driver.h"
#include "debug.h"
#include "utils.h"

#include <ntddser.h>
#include <ntstrsafe.h>

#if defined(EVENT_TRACING)
#include "io.tmh"
#endif

NTSTATUS fscc_io_reset_tx(struct fscc_port *port);
NTSTATUS fscc_io_reset_rx(struct fscc_port *port);

struct dma_frame *fscc_io_create_frame(struct fscc_port *port, UINT32 size_of_buffer)
{
	NTSTATUS status = STATUS_SUCCESS;
	PHYSICAL_ADDRESS temp_address;
	struct dma_frame *frame = 0;
	
	frame = (struct dma_frame *)ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(struct dma_frame), 'CSED');
	if(frame == NULL) {
		DbgPrint("Failed to make frame..\n");
		TraceEvents(TRACE_LEVEL_ERROR, TRACE_DEVICE, "ExAllocatePoolWithTag failed!");
		return 0;
	}
	status = WdfCommonBufferCreate(port->dma_enabler, sizeof(struct fscc_descriptor), WDF_NO_OBJECT_ATTRIBUTES, &frame->desc_buffer);
	if(!NT_SUCCESS(status)) {
		DbgPrint("Failed to make desc_buffer\n");
		ExFreePoolWithTag(frame, 'CSED');
		TraceEvents(TRACE_LEVEL_ERROR, TRACE_DEVICE, "WdfCommonBufferCreate failed!");
		return 0;
	}
	status = WdfCommonBufferCreate(port->dma_enabler, size_of_buffer, WDF_NO_OBJECT_ATTRIBUTES, &frame->data_buffer);
	if(!NT_SUCCESS(status)) {
		DbgPrint("Failed to make data_buffer\n");
		WdfObjectDelete(frame->desc_buffer);
		ExFreePoolWithTag(frame, 'CSED');
		TraceEvents(TRACE_LEVEL_ERROR, TRACE_DEVICE, "WdfCommonBufferCreate failed! %!STATUS!", status);
		return 0;
	}
	
	frame->desc = WdfCommonBufferGetAlignedVirtualAddress(frame->desc_buffer);
	temp_address = WdfCommonBufferGetAlignedLogicalAddress(frame->desc_buffer);
	frame->desc_physical_address = temp_address.LowPart;
	frame->desc_size = (UINT32)WdfCommonBufferGetLength(frame->desc_buffer);
	RtlZeroMemory(frame->desc, frame->desc_size);
	
	frame->buffer = WdfCommonBufferGetAlignedVirtualAddress(frame->data_buffer);
	temp_address = WdfCommonBufferGetAlignedLogicalAddress(frame->data_buffer);
	frame->desc->data_address = temp_address.LowPart;
	frame->data_size = (UINT32)WdfCommonBufferGetLength(frame->data_buffer);
	RtlZeroMemory(frame->buffer, frame->data_size);
	
	clear_timestamp(&frame->timestamp);
	
	return frame;
}

void fscc_io_destroy_frame(struct dma_frame *frame)
{
	RtlZeroMemory(frame->buffer, frame->data_size);
	frame->desc->data_address = 0;
	frame->buffer = 0;
	if(frame->data_buffer)
		WdfObjectDelete(frame->data_buffer);
	frame->data_buffer = 0;
	
	RtlZeroMemory(frame->desc, frame->desc_size);
	frame->desc_physical_address = 0;
	frame->desc = 0;
	if(frame->desc_buffer) 
		WdfObjectDelete(frame->desc_buffer);
	frame->desc_buffer = 0;
	
	ExFreePoolWithTag(frame, 'CSED');
	frame = 0;
}

void fscc_io_link_desc(struct dma_frame **descs, size_t number_of_buffers)
{
	size_t i;
	
	for(i=0;i<number_of_buffers;i++)
	{
		descs[i]->desc->next_descriptor = descs[i < number_of_buffers-1 ? i + 1 : 0]->desc_physical_address;
	}
}

NTSTATUS fscc_io_set_memory(struct fscc_port *port, struct fscc_memory *memory)
{
	NTSTATUS status;
	UINT32 orig_CCR0;

	return_val_if_untrue(port, STATUS_UNSUCCESSFUL);
	return_val_if_untrue(memory, STATUS_UNSUCCESSFUL);

	if (memory->rx_num != port->memory.rx_num || memory->rx_size != port->memory.rx_size) {
		orig_CCR0 = (UINT32)port->register_storage.CCR0;
		fscc_port_set_register(port, 0, CCR0_OFFSET, orig_CCR0 | RECD_BIT);
		fscc_io_destroy_rx(port);
		status = fscc_io_create_rx(port, memory->rx_num, memory->rx_size);
		if (!NT_SUCCESS(status)) {
			fscc_io_destroy_rx(port);
			TraceEvents(TRACE_LEVEL_ERROR, TRACE_DEVICE,
				"fscc_io_create_memory rx failed %!STATUS!", status);
			fscc_port_set_register(port, 0, CCR0_OFFSET, orig_CCR0);
			return status;
		}
		TraceEvents(TRACE_LEVEL_INFORMATION, TRACE_DEVICE, "Updated rx memory: Number: %u, Size: %u", port->memory.rx_num, port->memory.rx_size);
		fscc_port_set_register(port, 0, CCR0_OFFSET, orig_CCR0);
	}

	if (memory->tx_num != port->memory.tx_num || memory->tx_size != port->memory.tx_size) {
		fscc_io_destroy_tx(port);
		status = fscc_io_create_tx(port, memory->tx_num, memory->tx_size);
		if (!NT_SUCCESS(status)) {
			fscc_io_destroy_tx(port);
			TraceEvents(TRACE_LEVEL_ERROR, TRACE_DEVICE,
				"fscc_io_create_memory tx failed %!STATUS!", status);
			return status;
		}
		TraceEvents(TRACE_LEVEL_INFORMATION, TRACE_DEVICE, "Updated tx memory: Number: %u, Size: %u", port->memory.tx_num, port->memory.tx_size);
	}

	return STATUS_SUCCESS;
}

NTSTATUS fscc_io_get_memory(struct fscc_port *port, struct fscc_memory *memory)
{
	memory->tx_num = port->memory.tx_num;
	memory->rx_num = port->memory.rx_num;
	memory->tx_size = port->memory.tx_size;
	memory->rx_size = port->memory.rx_size;

	return STATUS_SUCCESS;
}

NTSTATUS fscc_io_create_rx(struct fscc_port *port, UINT32 number_of_buffers, UINT32 size_of_buffers)
{
	UINT32 i;
	
	if(number_of_buffers < 2) 
		number_of_buffers = 2;
	if(size_of_buffers % 4)
		size_of_buffers += (4 - (size_of_buffers % 4));
	
	port->rx_descriptors = (struct dma_frame **)ExAllocatePool2(POOL_FLAG_NON_PAGED, (sizeof(struct dma_frame *) * number_of_buffers), 'CSED');
	if(port->rx_descriptors == NULL) {
		TraceEvents(TRACE_LEVEL_ERROR, TRACE_DEVICE, "ExAllocatePoolWithTag for all rx desc failed!");
		DbgPrint("Failed all rx desc\n");
		port->memory.rx_num = 0;
		port->memory.rx_size = 0;
		return STATUS_UNSUCCESSFUL;
	}
	
	for(i=0;i<number_of_buffers;i++) {
		port->rx_descriptors[i] = fscc_io_create_frame(port, size_of_buffers);
		if(!port->rx_descriptors[i]) {
			TraceEvents(TRACE_LEVEL_ERROR, TRACE_DEVICE, "Failed to create rx frame at %d!", i);
			break;
		}

		if(i%2) 
			port->rx_descriptors[i]->desc->control = DESC_HI_BIT;
		else 
			port->rx_descriptors[i]->desc->control = 0;
					
		port->rx_descriptors[i]->desc->data_count = port->rx_descriptors[i]->data_size;
	}
	
	port->memory.rx_size = size_of_buffers;
	port->memory.rx_num = i;
	
	fscc_io_link_desc(port->rx_descriptors, port->memory.rx_num);

	return STATUS_SUCCESS;
}

NTSTATUS fscc_io_create_tx(struct fscc_port *port, UINT32 number_of_buffers, UINT32 size_of_buffers)
{
	UINT32 i;

	if(number_of_buffers < 2) 
		number_of_buffers = 2;
	if(size_of_buffers % 4)
		size_of_buffers += (4 - (size_of_buffers % 4));
	
	port->tx_descriptors = (struct dma_frame **)ExAllocatePool2(POOL_FLAG_NON_PAGED, (sizeof(struct dma_frame *) * number_of_buffers), 'CSED');
	if(port->tx_descriptors == NULL) {
		TraceEvents(TRACE_LEVEL_ERROR, TRACE_DEVICE, "ExAllocatePoolWithTag for all tx desc failed!");
		DbgPrint("Failed all tx desc\n");
		port->memory.tx_num = 0;
		port->memory.tx_size = 0;
		return STATUS_UNSUCCESSFUL;
	}
	
	for(i=0;i<number_of_buffers;i++) {
		port->tx_descriptors[i] = fscc_io_create_frame(port, size_of_buffers);
		if(!port->tx_descriptors[i]) {
			TraceEvents(TRACE_LEVEL_ERROR, TRACE_DEVICE, "Failed to create tx frame at %d!", i);
			break;
		}
		
		if(i%2) 
			port->tx_descriptors[i]->desc->control = DESC_HI_BIT;
		else 
			port->tx_descriptors[i]->desc->control = 0;
		
		port->tx_descriptors[i]->desc->data_count = 0;
		
	}
	
	port->memory.tx_size = size_of_buffers;
	port->memory.tx_num = i;
	
	fscc_io_link_desc(port->tx_descriptors, port->memory.tx_num);
	
	return STATUS_SUCCESS;
}

void fscc_io_destroy_rx(struct fscc_port *port)
{
	size_t i;
	
	fscc_dma_execute_STOP_R(port);
	fscc_dma_execute_RST_R(port);
	if(fscc_port_uses_dma(port))
		fscc_port_set_register(port, 2, DMA_RX_BASE_OFFSET, 0);
	
	if(!port->rx_descriptors) 
		return;
	
	for(i=0;i<port->memory.rx_num;i++) 
	{
		fscc_io_destroy_frame(port->rx_descriptors[i]);
	}
	
	ExFreePoolWithTag(port->rx_descriptors, 'CSED');
	port->rx_descriptors = 0;
	port->memory.rx_size = 0;
	port->memory.rx_num = 0;
}

void fscc_io_destroy_tx(struct fscc_port *port)
{
	size_t i;
	
	fscc_dma_execute_STOP_T(port);
	fscc_dma_execute_RST_T(port);
	if(fscc_port_uses_dma(port))
		fscc_port_set_register(port, 2, DMA_TX_BASE_OFFSET, 0);
	
	if(!port->tx_descriptors) 
		return;
	
	for(i=0;i<port->memory.tx_num;i++)
	{
		fscc_io_destroy_frame(port->tx_descriptors[i]);
	}
	
	ExFreePoolWithTag(port->tx_descriptors, 'CSED');
	port->tx_descriptors = 0;
	port->memory.tx_size = 0;
	port->memory.tx_num = 0;
}

NTSTATUS fscc_io_initialize(struct fscc_port *port)
{
	NTSTATUS status;
	WDF_DMA_ENABLER_CONFIG dma_config;
	struct fscc_dma *fsccdma = 0;
	WDF_OBJECT_ATTRIBUTES attributes;

	// The registers are 4 bytes.
	WdfDeviceSetAlignmentRequirement(port->device, FILE_LONG_ALIGNMENT);
	// Technically the descriptors allowed for 536870911 (0x1FFFFFFF) but rounding might be best.
	WDF_DMA_ENABLER_CONFIG_INIT(&dma_config, WdfDmaProfilePacket, 536870000);
	dma_config.EvtDmaEnablerFill = FsccEvtDmaEnablerFill;
	dma_config.EvtDmaEnablerEnable = FsccEvtDmaEnablerEnable;
	dma_config.EvtDmaEnablerSelfManagedIoStart = FsccEvtDmaEnablerSelfManagedIoStart;
	dma_config.EvtDmaEnablerSelfManagedIoStop = FsccEvtDmaEnablerSelfManagedIoStop;
	dma_config.EvtDmaEnablerDisable = FsccEvtDmaEnablerDisable;
	dma_config.EvtDmaEnablerFlush = FsccEvtDmaEnablerFlush;
	WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attributes, FSCC_DMA);
	status = WdfDmaEnablerCreate(port->device, &dma_config, &attributes, &port->dma_enabler);
	if(!NT_SUCCESS(status)) {
		port->has_dma = 0;
		TraceEvents(TRACE_LEVEL_ERROR, TRACE_DEVICE, "WdfDmaEnablerCreate failed: %!STATUS!", status);
		return status;
	}
	fsccdma = WdfObjectGet_FSCC_DMA(port->dma_enabler);
	fsccdma->device = port->device;

	return status;
}

NTSTATUS FsccEvtDmaEnablerFill(WDFDMAENABLER DmaEnabler)
{
	struct fscc_port *port = 0;
	struct fscc_dma *fsccdma = 0;
	NTSTATUS status;

	fsccdma = WdfObjectGet_FSCC_DMA(DmaEnabler);
	port = WdfObjectGet_FSCC_PORT(fsccdma->device);

	status = fscc_io_set_memory(port, &port->requested_memory);
	if (!NT_SUCCESS(status)) {
		TraceEvents(TRACE_LEVEL_ERROR, TRACE_DEVICE,
			"FsccEvtDmaEnablerFill - fscc_io_set_memory failed %!STATUS!", status);
		return status;
	}
	fscc_io_purge_rx(port);
	fscc_io_purge_tx(port);

	return STATUS_SUCCESS;
}

NTSTATUS FsccEvtDmaEnablerEnable(WDFDMAENABLER DmaEnabler)
{
	struct fscc_port *port = 0;
	struct fscc_dma *fsccdma = 0;

	fsccdma = WdfObjectGet_FSCC_DMA(DmaEnabler);
	port = WdfObjectGet_FSCC_PORT(fsccdma->device);

	// Does not work to resolve the hibernate issue.
	//WdfInterruptEnable(port->interrupt);

	port->dma_initialized = 1;
	return STATUS_SUCCESS;
}

NTSTATUS FsccEvtDmaEnablerSelfManagedIoStart(WDFDMAENABLER DmaEnabler)
{
	struct fscc_port* port = 0;
	struct fscc_dma* fsccdma = 0;

	fsccdma = WdfObjectGet_FSCC_DMA(DmaEnabler);
	port = WdfObjectGet_FSCC_PORT(fsccdma->device);

	// Turn set the CCR0 back to it's original value.
	// This is done because SelfManagedIoStop could have disabled the receiver.
	// Or this could be running on initialization.
	fscc_port_set_register(port, 0, CCR0_OFFSET, (UINT32)port->register_storage.CCR0);
	//fscc_dma_reset_master(port);

	return STATUS_SUCCESS;
}

NTSTATUS FsccEvtDmaEnablerSelfManagedIoStop(WDFDMAENABLER DmaEnabler)
{
	struct fscc_port* port = 0;
	struct fscc_dma* fsccdma = 0;

	fsccdma = WdfObjectGet_FSCC_DMA(DmaEnabler);
	port = WdfObjectGet_FSCC_PORT(fsccdma->device);

	// Turn the receiver off.
	fscc_port_set_register(port, 0, CCR0_OFFSET, (UINT32)(port->register_storage.CCR0 | RECD_BIT));

	return STATUS_SUCCESS;
}

NTSTATUS FsccEvtDmaEnablerDisable(WDFDMAENABLER DmaEnabler)
{
	struct fscc_port *port = 0;
	struct fscc_dma *fsccdma = 0;

	fsccdma = WdfObjectGet_FSCC_DMA(DmaEnabler);
	port = WdfObjectGet_FSCC_PORT(fsccdma->device);

	// Does not work to resolve the hibernate issue.
	//WdfInterruptDisable(port->interrupt);

	port->dma_initialized = 0;

	return STATUS_SUCCESS;
}

NTSTATUS FsccEvtDmaEnablerFlush(WDFDMAENABLER DmaEnabler)
{
	struct fscc_port *port = 0;
	struct fscc_dma *fsccdma = 0;

	fsccdma = WdfObjectGet_FSCC_DMA(DmaEnabler);
	port = WdfObjectGet_FSCC_PORT(fsccdma->device);
	
	fscc_io_destroy_tx(port);
	fscc_io_destroy_rx(port);

	return STATUS_SUCCESS;
}

NTSTATUS fscc_io_reset_rx(struct fscc_port *port) {
	NTSTATUS status;
	size_t i;
	
	fscc_dma_execute_STOP_R(port);
	status = fscc_io_execute_RRES(port);
	fscc_dma_execute_RST_R(port);
	for(i=0;i<port->memory.rx_num;i++)
	{
		port->rx_descriptors[i]->desc->control = DESC_HI_BIT;
		port->rx_descriptors[i]->desc->data_count = port->rx_descriptors[i]->data_size;
		clear_timestamp(&port->rx_descriptors[i]->timestamp);
	}
	port->user_rx_desc = 0;
	port->fifo_rx_desc = 0;
	port->rx_bytes_in_frame = 0;
	port->rx_frame_size = 0;
	
	return status;
}

NTSTATUS fscc_io_reset_tx(struct fscc_port *port) {
	NTSTATUS status;
	size_t i;
	
	fscc_dma_execute_STOP_T(port);
	status = fscc_io_execute_TRES(port);
	fscc_dma_execute_RST_T(port);
	for(i=0;i<port->memory.tx_num;i++)
	{
		port->tx_descriptors[i]->desc->control = DESC_CSTOP_BIT;
		port->tx_descriptors[i]->desc->data_count = 0;
		clear_timestamp(&port->tx_descriptors[i]->timestamp);
	}
	port->user_tx_desc = 0;
	port->fifo_tx_desc = 0;
	port->tx_bytes_in_frame = 0;
	port->tx_frame_size = 0;
	
	return status;
}

NTSTATUS fscc_io_purge_rx(struct fscc_port *port)
{
	UINT32 orig_CCR0;
	
	return_val_if_untrue(port, 0);

	TraceEvents(TRACE_LEVEL_INFORMATION, TRACE_DEVICE, "Purging receive data");
	
	orig_CCR0 = (UINT32)port->register_storage.CCR0;
	fscc_port_set_register(port, 0, CCR0_OFFSET, orig_CCR0 | RECD_BIT);
	
	WdfSpinLockAcquire(port->board_rx_spinlock);
	fscc_io_reset_rx(port);
	WdfSpinLockRelease(port->board_rx_spinlock);

	if(fscc_port_uses_dma(port)) {
		fscc_port_set_register(port, 2, DMA_RX_BASE_OFFSET, port->rx_descriptors[0]->desc_physical_address);
		fscc_dma_execute_GO_R(port);
	}
	
	WdfIoQueuePurgeSynchronously(port->read_queue);
	WdfIoQueuePurgeSynchronously(port->read_queue2);
	
	WdfIoQueueStart(port->read_queue);
	WdfIoQueueStart(port->read_queue2);
	
	fscc_port_set_register(port, 0, CCR0_OFFSET, orig_CCR0);
	
	return STATUS_SUCCESS;
}

NTSTATUS fscc_io_purge_tx(struct fscc_port *port)
{
	return_val_if_untrue(port, 0);

	TraceEvents(TRACE_LEVEL_INFORMATION, TRACE_DEVICE,
	"Purging transmit data");
	
	WdfSpinLockAcquire(port->board_tx_spinlock);
	fscc_io_reset_tx(port);
	WdfSpinLockRelease(port->board_tx_spinlock);
	
	if(fscc_port_uses_dma(port))
		fscc_port_set_register(port, 2, DMA_TX_BASE_OFFSET, port->tx_descriptors[0]->desc_physical_address);
	
	WdfIoQueuePurgeSynchronously(port->write_queue);
	WdfIoQueuePurgeSynchronously(port->write_queue2);

	WdfIoQueueStart(port->write_queue);
	WdfIoQueueStart(port->write_queue2);

	return STATUS_SUCCESS;
}

BOOLEAN fscc_dma_is_rx_running(struct fscc_port *port)
{
	UINT32 dstar_value = 0;

	return_val_if_untrue(port, 0);
	dstar_value = fscc_port_get_register(port, 2, DSTAR_OFFSET);
	
	if(port->channel==0) 
		return (dstar_value&0x1) ? 0 : 1;
	else 
		return (dstar_value&0x4) ? 0 : 1;
}

BOOLEAN fscc_dma_is_tx_running(struct fscc_port *port)
{
	UINT32 dstar_value = 0;

	return_val_if_untrue(port, 0);
	dstar_value = fscc_port_get_register(port, 2, DSTAR_OFFSET);
	
	if(port->channel==0) 
		return (dstar_value&0x2) ? 0 : 1;
	else 
		return (dstar_value&0x8) ? 0 : 1;
}

BOOLEAN fscc_dma_is_master_dead(struct fscc_port *port)
{
	UINT32 dstar_value = 0;
	
	return_val_if_untrue(port, 0);
	dstar_value = fscc_port_get_register(port, 2, DSTAR_OFFSET);
	
	return (dstar_value&0x10) ? 1 : 0;
}

// To reset the master, we need to write to the first port, so we skip port_set_register
void fscc_dma_reset_master(struct fscc_port *port)
{
	if (!port->has_dma) return;
	fscc_card_set_register(&port->card, 2, DMACCR_OFFSET, 0x10000);
}

NTSTATUS fscc_dma_execute_STOP_R(struct fscc_port *port)
{
	if(!fscc_port_uses_dma(port)) return STATUS_SUCCESS;
	return fscc_port_set_register(port, 2, DMACCR_OFFSET, 0x100);
}

NTSTATUS fscc_dma_execute_STOP_T(struct fscc_port *port)
{
	if(!fscc_port_uses_dma(port)) return STATUS_SUCCESS;
	return fscc_port_set_register(port, 2, DMACCR_OFFSET, 0x200);
}

NTSTATUS fscc_dma_execute_GO_R(struct fscc_port *port)
{
	if(!fscc_port_uses_dma(port)) return STATUS_SUCCESS;
	return fscc_port_set_register(port, 2, DMACCR_OFFSET, 0x1);
}

NTSTATUS fscc_dma_execute_GO_T(struct fscc_port *port)
{
	if(!fscc_port_uses_dma(port)) return STATUS_SUCCESS;
	return fscc_port_set_register(port, 2, DMACCR_OFFSET, 0x2);
}

NTSTATUS fscc_dma_execute_RST_R(struct fscc_port *port)
{
	if(!fscc_port_uses_dma(port)) return STATUS_SUCCESS;
	return fscc_port_set_register(port, 2, DMACCR_OFFSET, 0x10);
}

NTSTATUS fscc_dma_execute_RST_T(struct fscc_port *port)
{
	if(!fscc_port_uses_dma(port)) return STATUS_SUCCESS;
	return fscc_port_set_register(port, 2, DMACCR_OFFSET, 0x20);
}

unsigned fscc_io_get_RFCNT(struct fscc_port *port)
{
	UINT32 fifo_fc_value = 0;

	return_val_if_untrue(port, 0);

	fifo_fc_value = fscc_port_get_register(port, 0, FIFO_FC_OFFSET);

	return (unsigned)(fifo_fc_value & 0x000003ff);
}

unsigned fscc_io_get_TFCNT(struct fscc_port *port)
{
	UINT32 fifo_fc_value = 0;

	return_val_if_untrue(port, 0);

	fifo_fc_value = fscc_port_get_register(port, 0, FIFO_FC_OFFSET);

	return (unsigned)((fifo_fc_value & 0x01ff0000) >> 16);
}

unsigned fscc_io_get_RXCNT(struct fscc_port *port)
{
	UINT32 fifo_bc_value = 0;

	return_val_if_untrue(port, 0);

	fifo_bc_value = fscc_port_get_register(port, 0, FIFO_BC_OFFSET);

	/* Not sure why, but this can be larger than 8192. We add
	the 8192 check here so other code can count on the value
	not being larger than 8192. */
	fifo_bc_value = fifo_bc_value & 0x00003FFF;
	return (fifo_bc_value > 8192) ? 0 : fifo_bc_value;
}

unsigned fscc_io_get_TXCNT(struct fscc_port *port)
{
	UINT32 fifo_bc_value = 0;

	return_val_if_untrue(port, 0);

	fifo_bc_value = fscc_port_get_register(port, 0, FIFO_BC_OFFSET);

	return (fifo_bc_value & 0x1FFF0000) >> 16;
}

NTSTATUS fscc_io_execute_TRES(struct fscc_port *port)
{
	return fscc_port_set_register(port, 0, CMDR_OFFSET, 0x08000000);
}

NTSTATUS fscc_io_execute_RRES(struct fscc_port *port)
{
	return fscc_port_set_register(port, 0, CMDR_OFFSET, 0x00020000);
}

NTSTATUS fscc_dma_port_enable(struct fscc_port *port)
{
	return fscc_port_set_register(port, 2, DMACCR_OFFSET, 0x03000000);
}

NTSTATUS fscc_dma_port_disable(struct fscc_port *port)
{
	fscc_dma_execute_STOP_T(port);
	fscc_dma_execute_STOP_R(port);
	fscc_dma_execute_RST_T(port);
	fscc_dma_execute_RST_R(port);
	return fscc_port_set_register(port, 2, DMACCR_OFFSET, 0x00000000);
}

UINT32 fscc_user_next_read_size(struct fscc_port *port, UINT32 *bytes)
{
	size_t i, cur_desc;
	UINT32 control = 0;
	
	*bytes = 0;
	cur_desc = port->user_rx_desc;
	for(i = 0; i < port->memory.rx_num; i++) {
		control = port->rx_descriptors[cur_desc]->desc->control;
		
		// If neither FE or CSTOP, desc is unfinished.
		if(!(control&DESC_FE_BIT) && !(control&DESC_CSTOP_BIT))
			break;
		
		if((control&DESC_FE_BIT) && (control&DESC_CSTOP_BIT)) {
			// CSTOP and FE means this is the final desc in a finished frame. Return
			// CNT to get the total size of the frame.
			*bytes = (control & DMA_MAX_LENGTH);
			return 1;
		}
		
		*bytes += port->rx_descriptors[cur_desc]->desc->data_count;

		cur_desc++;
		if(cur_desc == port->memory.rx_num) 
			cur_desc = 0;
	}
	
	return 0;
}

void fscc_dma_apply_timestamps(struct fscc_port *port)
{
	size_t i, cur_desc;
	UINT32 control = 0;

	WdfSpinLockAcquire(port->board_rx_spinlock);	
	cur_desc = port->user_rx_desc;
	for(i=0;i<port->memory.rx_num;i++) {
		control = port->rx_descriptors[cur_desc]->desc->control;

		if(!(control&DESC_FE_BIT) && !(control&DESC_CSTOP_BIT))
			break;
		
		if(timestamp_is_empty(&port->rx_descriptors[cur_desc]->timestamp))
			set_timestamp(&port->rx_descriptors[cur_desc]->timestamp);
		
		cur_desc++;
		if(cur_desc == port->memory.rx_num) 
			cur_desc = 0;
	}
	WdfSpinLockRelease(port->board_rx_spinlock);
}

size_t fscc_user_get_tx_space(struct fscc_port *port)
{
	size_t i, cur_desc;
	size_t space = 0;
	
	cur_desc = port->user_tx_desc;
	for(i = 0; i < port->memory.tx_num; i++) {
		if((port->tx_descriptors[cur_desc]->desc->control&DESC_CSTOP_BIT)!=DESC_CSTOP_BIT) 
			break;
		
		space += port->tx_descriptors[cur_desc]->data_size;

		cur_desc++;
		if(cur_desc == port->memory.tx_num) 
			cur_desc = 0;
	}
	
	return space;
}

#define TX_FIFO_SIZE 4096
int fscc_fifo_write_data(struct fscc_port *port)
{
	UINT32 fifo_space, write_length, i, frame_size = 0;
	UINT32 txcnt, tfcnt, data_written = 0;

	for (i = 0; i < port->memory.tx_num; i++) {
		// This descriptor has no data, so break.
		if ((port->tx_descriptors[port->fifo_tx_desc]->desc->control & DESC_CSTOP_BIT) == DESC_CSTOP_BIT)
			break;

		// Determine the maximum amount of data that can fit
		txcnt = fscc_io_get_TXCNT(port);
		fifo_space = TX_FIFO_SIZE - txcnt - 1;
		fifo_space -= (fifo_space % 4);

		// If the upcoming descriptor can't fit in the FIFO, break.
		write_length = port->tx_descriptors[port->fifo_tx_desc]->desc->data_count;

		// Get the lesser.
		if (fifo_space < write_length) write_length = fifo_space;
		if (write_length == 0) return 0;

		// If this is a new frame and we can't fit another frame into the frame_count, break.
		if ((port->tx_descriptors[port->fifo_tx_desc]->desc->control & DESC_FE_BIT) == DESC_FE_BIT) {
			tfcnt = fscc_io_get_TFCNT(port);
			if (tfcnt > 254) 
				break;
			frame_size = port->tx_descriptors[port->fifo_tx_desc]->desc->control & DMA_MAX_LENGTH;
			port->tx_descriptors[port->fifo_tx_desc]->desc->control = port->tx_descriptors[port->fifo_tx_desc]->desc->control & ~DESC_FE_BIT;
		}

		// Load the fifo.
		fscc_port_set_register_rep(port, 0, FIFO_OFFSET, (char*)port->tx_descriptors[port->fifo_tx_desc]->buffer, write_length);
		data_written += write_length;
		fifo_space -= write_length;
		port->tx_descriptors[port->fifo_tx_desc]->desc->data_count -= write_length;

		// If this is a new frame, start the transmit and reset the frame_size.
		if (frame_size) {
			TraceEvents(TRACE_LEVEL_INFORMATION, TRACE_DEVICE, "CH%d: fifo_write transmiting a frame of %d bytes, starting at descriptor %d.", port->channel, frame_size, port->fifo_tx_desc);
			fscc_port_set_register(port, 0, BC_FIFO_L_OFFSET, frame_size);
			fscc_io_execute_transmit(port, 0);
			frame_size = 0;
		}

		// Move it back
		if (port->tx_descriptors[port->fifo_tx_desc]->desc->data_count) {
			RtlMoveMemory(port->tx_descriptors[port->fifo_tx_desc]->buffer,
				port->tx_descriptors[port->fifo_tx_desc]->buffer + write_length,
				port->tx_descriptors[port->fifo_tx_desc]->desc->data_count);
			MemoryBarrier();
			break;
		}
		else
			port->tx_descriptors[port->fifo_tx_desc]->desc->control = DESC_CSTOP_BIT;

		MemoryBarrier();
		
		// Move on to the next descriptor in the ring.
		port->fifo_tx_desc++;
		if (port->fifo_tx_desc == port->memory.tx_num)
			port->fifo_tx_desc = 0;
	}
	if(data_written)
		DbgPrint("Loaded %d bytes into the TxFIFO\n", data_written);
	return data_written;
}

int fscc_fifo_read_data(struct fscc_port* port)
{
	size_t i;
	unsigned rxcnt, receive_length = 0;
	UINT32 new_control = 0;
	UINT32 total_from_fifo = 0;

	for(i = 0; i < port->memory.rx_num; i++) {
		
		// This descriptor is already used, we're full up!
		new_control = port->rx_descriptors[port->fifo_rx_desc]->desc->control;
		if((new_control&DESC_CSTOP_BIT)==DESC_CSTOP_BIT)
			break;

		// We want to get the RXCNT before we get the RFCNT, because things can happen inbetween.
		rxcnt = fscc_io_get_RXCNT(port);

		// Check to see if we have a new frame length, and store it if so.
		if (port->rx_frame_size == 0) {
			if (fscc_io_get_RFCNT(port)) {
				port->rx_frame_size = fscc_port_get_register(port, 0, BC_FIFO_L_OFFSET);
				TraceEvents(TRACE_LEVEL_INFORMATION, TRACE_DEVICE, "CH%d: fifo_read creating a frame of %d bytes, starting at descriptor %d.", port->channel, port->rx_frame_size, port->fifo_rx_desc);
			}
		}
		
		// If we have a frame length, all data must have been moved into the FIFO already.
		// Therefore we can finish it off.
		// Otherwise, we only move data if we have a full descriptors worth
		// BEFORE we checked the RFCNT.
		// If we move RXCNT after the RFCNT, we could have a race condition.
		if(port->rx_frame_size) {
			// Therefore, the remaining data in the frame is length-size.
			// Unless its negative, then WHOOPS.
			if (port->rx_frame_size > port->rx_bytes_in_frame)
				receive_length = port->rx_frame_size - port->rx_bytes_in_frame;
			else {
				receive_length = 0;
				// This doesn't actually seem to cause an error when it triggers. Which is strange? I don't know
				// why not, I assumed it would honestly. It should, right?
			}
		}
		else {
			receive_length = rxcnt - (rxcnt % 4);
			if (receive_length < port->rx_descriptors[port->fifo_rx_desc]->data_size) break;
		}

		// We should only move in as much data as the descriptor can hold so far.
		receive_length = min(receive_length, port->rx_descriptors[port->fifo_rx_desc]->data_size - (new_control&DMA_MAX_LENGTH));

		// Instead of breaking out if this is 0, we move on to allow the FE/CSTOP processing.
		if(receive_length)
			fscc_port_get_register_rep(port, 0, FIFO_OFFSET, (char *)port->rx_descriptors[port->fifo_rx_desc]->buffer+(new_control&DMA_MAX_LENGTH), receive_length);
		new_control += receive_length;
		port->rx_bytes_in_frame += receive_length;
		total_from_fifo += receive_length;

		// We've finished this descriptor, so we finalize it.
		// Non-FE desc don't need to set control:CNT, so we don't.
		if((new_control&DMA_MAX_LENGTH) >= (unsigned)port->rx_descriptors[port->fifo_rx_desc]->data_size) {
			new_control = port->rx_descriptors[port->fifo_rx_desc]->data_size;
			new_control |= DESC_CSTOP_BIT;
			set_timestamp(&port->rx_descriptors[port->fifo_rx_desc]->timestamp);
		}
		
		// We have a frame
		if(port->rx_frame_size > 0) {
			// We've finished a frame, so we finalize it and clean up a bit.
			// FE desc should set control:CNT = total_frame.
			if(port->rx_bytes_in_frame >= port->rx_frame_size) {
				new_control = port->rx_frame_size;
				new_control |= DESC_CSTOP_BIT;
				new_control |= DESC_FE_BIT;
				port->rx_frame_size = 0;
				port->rx_bytes_in_frame = 0;
			}
		}
		
		port->rx_descriptors[port->fifo_rx_desc]->desc->control = new_control;

		// Desc isn't finished, which means we're out of data.
		if((new_control&DESC_CSTOP_BIT)!=DESC_CSTOP_BIT)
			break;

		port->fifo_rx_desc++;
		if(port->fifo_rx_desc == port->memory.rx_num) 
			port->fifo_rx_desc = 0;
	}
	MemoryBarrier();
	return STATUS_SUCCESS;
}

int fscc_user_write_frame(struct fscc_port *port, char *buf, UINT32 data_length, UINT32 *out_length)
{
	size_t i;
	int status = STATUS_SUCCESS;
	UINT32 new_control = 0;
	UINT32 transmit_length;
	UINT32 start_desc = 0;
	
	*out_length = 0;

	for(i = 0; i < port->memory.tx_num; i++) {
		if((port->tx_descriptors[port->user_tx_desc]->desc->control&DESC_CSTOP_BIT)!=DESC_CSTOP_BIT) {
			status = STATUS_BUFFER_TOO_SMALL;
			break;
		}
		if(start_desc==0)
			start_desc = port->tx_descriptors[port->user_tx_desc]->desc_physical_address;
		transmit_length = min(data_length - *out_length,  port->tx_descriptors[port->user_tx_desc]->data_size);
		
		RtlCopyMemory(port->tx_descriptors[port->user_tx_desc]->buffer, buf + *out_length, transmit_length);
		*out_length += transmit_length;
		port->tx_descriptors[port->user_tx_desc]->desc->data_count = transmit_length;
		new_control = DESC_HI_BIT;
		if(i == 0) {
			new_control |= DESC_FE_BIT;
			new_control |= data_length;
			TraceEvents(TRACE_LEVEL_INFORMATION, TRACE_DEVICE, "CH%d: user_write loading a frame of %d bytes, starting at descriptor %d.", port->channel, data_length, port->user_tx_desc);
		}
		else {
			new_control |= transmit_length;
		}
		port->tx_descriptors[port->user_tx_desc]->desc->control = new_control;
		
		port->user_tx_desc++;
		if(port->user_tx_desc == port->memory.tx_num) 
			port->user_tx_desc = 0;
		if(*out_length == data_length)
			break;
	}

	// There is no additional prep for DMA.. so lets just start it.
	if (fscc_port_uses_dma(port) && !fscc_dma_is_tx_running(port)) {
		fscc_port_set_register(port, 2, DMA_TX_BASE_OFFSET, start_desc);
		fscc_io_execute_transmit(port, 1);

	}

	return status;
}

int fscc_user_read_frame(struct fscc_port *port, char *buf, UINT32 buf_length, UINT32 *out_length)
{
	NTSTATUS status = STATUS_BUFFER_TOO_SMALL;
	UINT32 i;
	int frame_ready = 0;
	UINT32 bytes_in_descriptor = 0, bytes_to_move = 0;
	UINT32 bytes_to_add = 0, bytes_to_remove = 0;
	UINT32 frame_size = 0, filled_frame_size = 0;
	UINT32 total_valid_data = 0;
	UINT32 control = 0;
	
	return_val_if_untrue(port, STATUS_UNSUCCESSFUL);
	
	*out_length = 0;

	do {
		// No frame? break.
		frame_ready = fscc_user_next_read_size(port, &frame_size);
		if(!frame_ready) break;
	
		// We need to track the bytes added to the output and the bytes
		// we need to remove from the descriptors.
		total_valid_data = frame_size;
		bytes_to_add = bytes_to_remove = total_valid_data;
		bytes_to_add -= (port->append_status) ? 0 : 2;
		filled_frame_size = 0;
		
		// Current data + next frame too big? break.
		if((*out_length + bytes_to_add + (port->append_timestamp) ? sizeof(fscc_timestamp) : 0) > buf_length) break; 

		for (i = 0; i < port->memory.rx_num; i++) 
		{
			control = port->rx_descriptors[port->user_rx_desc]->desc->control;

			bytes_in_descriptor = port->rx_descriptors[port->user_rx_desc]->desc->data_count;
			if ((control & DESC_FE_BIT) && (control & DESC_CSTOP_BIT)) {
				// CSTOP and FE means this is the final desc in a finished frame.
				// CNT to get the total size of the frame, so we subtract already gathered bytes.
				bytes_in_descriptor = (control & DMA_MAX_LENGTH) - filled_frame_size;
				TraceEvents(TRACE_LEVEL_INFORMATION, TRACE_DEVICE, "CH%d: user_read finishing a frame of %d bytes, starting at descriptor %d.", port->channel, (control & DMA_MAX_LENGTH), port->user_rx_desc);
			}
			
			// This should only occur when append_status = 0 and it's the last descriptor
			if (bytes_in_descriptor > bytes_to_add)
				bytes_to_move = bytes_to_add;
			else
				bytes_to_move = bytes_in_descriptor;

			if (bytes_to_move)
				RtlCopyMemory(buf + *out_length, port->rx_descriptors[port->user_rx_desc]->buffer, bytes_to_move);

			*out_length += bytes_to_move;
			bytes_to_add -= bytes_to_move;
			filled_frame_size += bytes_in_descriptor;
			if (bytes_in_descriptor > bytes_to_remove) bytes_to_remove = 0;
			else bytes_to_remove -= bytes_in_descriptor;

			if (bytes_to_add == 0 && port->append_timestamp) {
				if (timestamp_is_empty(&port->rx_descriptors[port->user_rx_desc]->timestamp))
					set_timestamp(&port->rx_descriptors[port->user_rx_desc]->timestamp);
				RtlCopyMemory(buf + *out_length, &port->rx_descriptors[port->user_rx_desc]->timestamp, sizeof(fscc_timestamp));
				*out_length += sizeof(fscc_timestamp);
			}
			clear_timestamp(&port->rx_descriptors[port->user_rx_desc]->timestamp);
			port->rx_descriptors[port->user_rx_desc]->desc->control = DESC_HI_BIT;

			port->user_rx_desc++;
			if (port->user_rx_desc == port->memory.rx_num)
				port->user_rx_desc = 0;
			
			// Finished a frame? break.
			if (bytes_to_remove == 0) {
				status = STATUS_SUCCESS;
				break;
			}
		}
	} while (port->rx_multiple);


	return status;
}

int fscc_user_read_stream(struct fscc_port *port, char *buf, UINT32 buf_length, UINT32 *out_length)
{
	size_t i;
	UINT32 receive_length = 0;
	
	return_val_if_untrue(port, STATUS_UNSUCCESSFUL);
	
	*out_length = 0;
	for(i = 0; i < port->memory.rx_num; i++) {
		// If the descriptor isn't finished, break.
		if(!(port->rx_descriptors[port->user_rx_desc]->desc->control&DESC_CSTOP_BIT))
			break;

		// If the descriptor's data can't fit, break.
		if (buf_length < *out_length + port->rx_descriptors[port->user_rx_desc]->desc->data_count)
			break;
		
		receive_length = port->rx_descriptors[port->user_rx_desc]->desc->data_count;
		RtlCopyMemory(buf + *out_length, port->rx_descriptors[port->user_rx_desc]->buffer, receive_length);
		*out_length += receive_length;
		
		port->rx_descriptors[port->user_rx_desc]->desc->control = DESC_HI_BIT;

		port->user_rx_desc++;
		if(port->user_rx_desc == port->memory.rx_num) 
			port->user_rx_desc = 0;
	}
	
	return STATUS_SUCCESS;
}

unsigned fscc_io_has_incoming_data(struct fscc_port *port)
{
	int frame_waiting = 0;
	UINT32 bytes_waiting = 0;
	
	return_val_if_untrue(port, 0);

	frame_waiting = fscc_user_next_read_size(port, &bytes_waiting);
	if(fscc_io_is_streaming(port)) return bytes_waiting;
	else return frame_waiting;
}

void fscc_io_execute_transmit(struct fscc_port *port, unsigned dma)
{
	unsigned command_register = 0;
	unsigned command_value = 0;
	unsigned command_bar = 0;

	return_if_untrue(port);
	
	if (dma) {
		command_bar = 2;
		command_register = DMACCR_OFFSET;
		command_value = 0x00000002;
		
		if (port->tx_modifiers & XREP)
		command_value |= 0x40000000;

		if (port->tx_modifiers & TXT)
		command_value |= 0x10000000;

		if (port->tx_modifiers & TXEXT)
		command_value |= 0x20000000;

		fscc_port_set_register(port, command_bar, command_register, command_value);
	}
	else {
		command_bar = 0;
		command_register = CMDR_OFFSET;
		command_value = 0x01000000;

		if (port->tx_modifiers & XREP)
		command_value |= 0x02000000;

		if (port->tx_modifiers & TXT)
		command_value |= 0x10000000;

		if (port->tx_modifiers & TXEXT)
		command_value |= 0x20000000;
		
		fscc_port_set_register(port, command_bar, command_register, command_value);
	}
}

BOOLEAN fscc_port_uses_dma(struct fscc_port *port)
{
	return_val_if_untrue(port, 0);

	if (port->force_fifo) return FALSE;

	return port->has_dma;
}

unsigned fscc_io_is_streaming(struct fscc_port *port)
{
	unsigned transparent_mode = 0;
	unsigned xsync_mode = 0;
	unsigned rlc_mode = 0;
	unsigned fsc_mode = 0;
	unsigned ntb = 0;

	return_val_if_untrue(port, 0);

	transparent_mode = ((port->register_storage.CCR0 & 0x3) == 0x2) ? 1 : 0;
	xsync_mode = ((port->register_storage.CCR0 & 0x3) == 0x1) ? 1 : 0;
	rlc_mode = (port->register_storage.CCR2 & 0xffff0000) ? 1 : 0;
	fsc_mode = (port->register_storage.CCR0 & 0x700) ? 1 : 0;
	ntb = (port->register_storage.CCR0 & 0x70000) >> 16;

	return ((transparent_mode || xsync_mode) && !(rlc_mode || fsc_mode || ntb)) ? 1 : 0;
}

VOID FsccEvtIoRead(IN WDFQUEUE Queue, IN WDFREQUEST Request, IN size_t Length)
{
	NTSTATUS status = STATUS_SUCCESS;
	struct fscc_port *port = 0;

	port = WdfObjectGet_FSCC_PORT(WdfIoQueueGetDevice(Queue));
	
	/* The user is requsting 0 bytes so return immediately */
	if (Length == 0) {
		WdfRequestCompleteWithInformation(Request, STATUS_SUCCESS, Length);
		return;
	}

	status = WdfRequestForwardToIoQueue(Request, port->read_queue2);
	if (!NT_SUCCESS(status)) {
		TraceEvents(TRACE_LEVEL_ERROR, TRACE_DEVICE,
		"WdfRequestForwardToIoQueue failed %!STATUS!", status);
		WdfRequestComplete(Request, status);
		return;
	}

	process_read(port);
}

VOID FsccEvtIoWrite(IN WDFQUEUE Queue, IN WDFREQUEST Request, IN size_t Length)
{
	NTSTATUS status;
	struct fscc_port* port = 0;

	port = WdfObjectGet_FSCC_PORT(WdfIoQueueGetDevice(Queue));

	if (Length == 0) {
		WdfRequestCompleteWithInformation(Request, STATUS_SUCCESS, Length);
		return;
	}

	if (Length > (port->memory.tx_size * port->memory.tx_num)) {
		WdfRequestComplete(Request, STATUS_BUFFER_TOO_SMALL);
		return;
	}

	status = WdfRequestForwardToIoQueue(Request, port->blocking_request_queue);
	if (!NT_SUCCESS(status)) {
		TraceEvents(TRACE_LEVEL_ERROR, TRACE_DEVICE, "WdfRequestForwardToIoQueue failed %x", status);
		WdfRequestComplete(Request, status);
		return;
	}

	process_write(port);
}

// Fills the internal buffers with transmit data.
NTSTATUS process_write(struct fscc_port* port)
{
	NTSTATUS status;
	WDFREQUEST Request;
	WDF_REQUEST_PARAMETERS params;
	char* data_buffer = NULL;
	UINT32 Length;
	UINT32 write_count = 0;


	WdfSpinLockAcquire(port->board_tx_spinlock);
	while (1) {
		status = WdfIoQueueRetrieveNextRequest(port->blocking_request_queue, &Request);
		if (!NT_SUCCESS(status)) {
			if (status != STATUS_NO_MORE_ENTRIES) {
				TraceEvents(TRACE_LEVEL_ERROR, TRACE_DEVICE, "WdfIoQueueRetrieveNextRequest failed %x", status);
			}
			break;
		}
		WDF_REQUEST_PARAMETERS_INIT(&params);
		WdfRequestGetParameters(Request, &params);
		Length = (UINT32)params.Parameters.Write.Length;

		if (fscc_user_get_tx_space(port) < Length) {
			if (port->blocking_write) {
				status = WdfRequestRequeue(Request);
				if (!NT_SUCCESS(status)) {
					TraceEvents(TRACE_LEVEL_ERROR, TRACE_DEVICE, "WdfRequestForwardToIoQueue failed %x", status);
					WdfRequestComplete(Request, status);
				}
				break;
			}
			else {
				WdfRequestComplete(Request, STATUS_BUFFER_TOO_SMALL);
				break;
			}
		}

		/* Checks to make sure there is a clock present. */
		if (port->ignore_timeout == FALSE && fscc_port_timed_out(port)) {
			TraceEvents(TRACE_LEVEL_WARNING, TRACE_DEVICE, "device stalled (wrong clock mode?)");
			WdfRequestComplete(Request, STATUS_IO_TIMEOUT);
			break;
		}

		status = WdfRequestRetrieveInputBuffer(Request, Length, (PVOID*)&data_buffer, NULL);
		if (!NT_SUCCESS(status)) {
			TraceEvents(TRACE_LEVEL_ERROR, TRACE_DEVICE, "WdfRequestRetrieveInputBuffer failed %x", status);
			WdfRequestComplete(Request, status);
			continue;
		}
		status = fscc_user_write_frame(port, data_buffer, (UINT32)Length, &write_count);

		if (port->wait_on_write) {
			status = WdfRequestForwardToIoQueue(Request, port->write_queue2);
			if (!NT_SUCCESS(status)) {
				TraceEvents(TRACE_LEVEL_ERROR, TRACE_DEVICE, "WdfRequestForwardToIoQueue failed %x", status);
				WdfRequestComplete(Request, status);
			}
		}
		else {
			WdfRequestCompleteWithInformation(Request, status, write_count);

		}
	}
	if (!fscc_port_uses_dma(port)) {
		fscc_fifo_write_data(port);
	}

	WdfSpinLockRelease(port->board_tx_spinlock);
	return STATUS_SUCCESS;
}

NTSTATUS process_read(struct fscc_port* port)
{
	NTSTATUS status = STATUS_SUCCESS;
	PCHAR data_buffer = NULL;
	UINT32 read_count = 0;
	WDFREQUEST request;
	unsigned length = 0;
	WDF_REQUEST_PARAMETERS params;
	UINT32 frame_ready, streaming;
	UINT32 bytes_ready;

	if (port->dma_initialized != 1) return 0;

	WdfSpinLockAcquire(port->board_rx_spinlock);
	
	if (!fscc_port_uses_dma(port))
		fscc_fifo_read_data(port);

	while (1) {
		streaming = fscc_io_is_streaming(port);
		frame_ready = fscc_user_next_read_size(port, &bytes_ready);
		if (bytes_ready == 0) break;
		if (!streaming && !frame_ready) break;

		status = WdfIoQueueRetrieveNextRequest(port->read_queue2, &request);
		if (!NT_SUCCESS(status)) {
			if (status != STATUS_NO_MORE_ENTRIES) {
				TraceEvents(TRACE_LEVEL_ERROR, TRACE_DEVICE, "WdfIoQueueRetrieveNextRequest failed %!STATUS!", status);
			}
			break;
		}


		WDF_REQUEST_PARAMETERS_INIT(&params);
		WdfRequestGetParameters(request, &params);
		length = (unsigned)params.Parameters.Read.Length;

		status = WdfRequestRetrieveOutputBuffer(request, length, (PVOID*)&data_buffer, NULL);
		if (!NT_SUCCESS(status)) {
			TraceEvents(TRACE_LEVEL_ERROR, TRACE_DEVICE, "WdfRequestRetrieveOutputBuffer failed %!STATUS!", status);
			WdfRequestComplete(request, status);
			continue;
		}

		if (streaming) status = fscc_user_read_stream(port, data_buffer, length, &read_count);
		else status = fscc_user_read_frame(port, data_buffer, length, &read_count);

		if (!NT_SUCCESS(status)) {
			TraceEvents(TRACE_LEVEL_WARNING, TRACE_DEVICE, "fscc_port_{frame,stream}_read failed %!STATUS!", status);
			WdfRequestComplete(request, status);
			continue;
		}

		WdfRequestCompleteWithInformation(request, status, read_count);
	}

	WdfSpinLockRelease(port->board_rx_spinlock);
	return STATUS_SUCCESS;
}
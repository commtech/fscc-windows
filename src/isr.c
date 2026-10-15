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


#include "isr.h"
#include "port.h" /* struct fscc_port */
#include "utils.h" /* port_exists */
#include "debug.h"

#if defined(EVENT_TRACING)
#include "isr.tmh"
#endif

#pragma warning( disable: 4127 )

#define TX_FIFO_SIZE 4096
#define MAX_LEFTOVER_BYTES 3


//
// JRD
// For reasons completely unclear to me, at this time, when Windows 10 goes into sleep mode, it will no longer
// receive any interrupts even after it wakes back up. This was tested by putting debug prints in fscc_isr 
// and running some basic io before and after hibernate. Before: DbgPrints. After: No DbgPrints.
// Currently the timer still manages to handle IO with DMA, just at a much much slower speed than interrupt driven IO.
// Not really an acceptable solution, but a happy coincidence all the same.
//
// I've also hooked into EVT_WDF_INTERRUPT_ENABLE and EVT_WDF_INTERRUPT_DISABLE and confirmed that the interrupts
// are getting both enabled and disabled appropriately on sleep/etc. This test has since been removed after being
// proven.
//
// Idea for next test - add a direct ISR register read to the timer test to see if the ISR is still changing
// even after it hibernates, and the computer simply isn't getting the 'message'.
// TESTED, as far as I can tell the isr stops changing. This indicates a firmware or hardware bug. I also
// tested the IMR register to make sure that it wasn't getting overwritten with 0xffffffff or something after 
// it was put to sleep. It seems to retain its original value, so that doesn't seem to be the cause.
// 
// Also test older drivers. I don't think this used to happen. What's different?
// TESTED, problem existed in 2.7.8 too
//

BOOLEAN fscc_isr(WDFINTERRUPT Interrupt, ULONG MessageID)
{
	struct fscc_port *port = 0;
	BOOLEAN handled = FALSE;
	unsigned isr_value = 0;

	UNREFERENCED_PARAMETER(MessageID);

	port = WdfObjectGet_FSCC_PORT(WdfInterruptGetDevice(Interrupt));

	isr_value = fscc_port_get_register(port, 0, ISR_OFFSET);

	if (!isr_value)
		return handled;

	handled = TRUE;

	port->last_isr_value |= isr_value;

	WdfInterruptQueueDpcForIsr(Interrupt);

	return handled;
}

void isr_alert_worker(struct fscc_port *port, UINT32 isr_value)
{
	NTSTATUS status = STATUS_SUCCESS;
	WDFREQUEST Request;
	unsigned *mask = 0;
	unsigned *matches = 0;
	WDFREQUEST tagRequest = NULL;
	WDFREQUEST prevTagRequest = NULL;
	
	do {
		status = WdfIoQueueFindRequest(
		port->isr_queue,
		prevTagRequest,
		NULL,
		NULL,
		&tagRequest
		);

		if (prevTagRequest) {
			WdfObjectDereference(prevTagRequest);
		}
		if (status == STATUS_NO_MORE_ENTRIES) {
			break;
		}
		if (status == STATUS_NOT_FOUND) {
			//
			// The prevTagRequest request has disappeared from the
			// queue. There might be other requests that match
			// the criteria, so restart the search. 
			//
			prevTagRequest = tagRequest = NULL;
			continue;
		}
		if (!NT_SUCCESS(status)) { 
			TraceEvents(TRACE_LEVEL_ERROR, TRACE_DEVICE,
			"WdfIoQueueFindRequest failed %!STATUS!",
			status);
			break;
		}

		status = WdfRequestRetrieveInputBuffer(tagRequest,
		sizeof(*mask), (PVOID *)&mask, NULL);
		if (!NT_SUCCESS(status)) {
			TraceEvents(TRACE_LEVEL_WARNING, TRACE_DEVICE,
			"WdfRequestRetrieveInputBuffer failed %!STATUS!", status);
			WdfObjectDereference(tagRequest);
			break;
		}

		status = WdfRequestRetrieveOutputBuffer(tagRequest,
		sizeof(*matches), (PVOID *)&matches, NULL);
		if (!NT_SUCCESS(status)) {
			TraceEvents(TRACE_LEVEL_WARNING, TRACE_DEVICE,
			"WdfRequestRetrieveOutputBuffer failed %!STATUS!", status);
			WdfObjectDereference(tagRequest);
			break;
		}

		if (isr_value & *mask) {
			//
			// Found a match. Retrieve the request from the queue.
			//

			status = WdfIoQueueRetrieveFoundRequest(
			port->isr_queue,
			tagRequest,
			&Request
			);

			WdfObjectDereference(tagRequest);
			if (status == STATUS_NOT_FOUND) {
				//
				// The tagRequest request has disappeared from the
				// queue. There might be other requests that match 
				// the criteria, so restart the search. 
				//
				prevTagRequest = tagRequest = NULL;
				continue;
			}
			if (!NT_SUCCESS(status)) {
				TraceEvents(TRACE_LEVEL_ERROR, TRACE_DEVICE,
				"WdfIoQueueRetrieveFoundRequest failed %!STATUS!",
				status);
				break;
			}
			//
			//  Found a request.
			//
			prevTagRequest = tagRequest = NULL;
			*matches = isr_value & *mask;
			WdfRequestCompleteWithInformation(Request, status, sizeof(*matches));
		} else {
			//
			// This request is not the correct one. Drop the reference 
			// on the tagRequest after the driver obtains the next request.
			//
			prevTagRequest = tagRequest;
		}
	} while (TRUE);

#ifdef DEBUG
	//print_interrupts(isr_value);
#endif
}

void alls_worker(WDFDPC Dpc)
{
	struct fscc_port *port = 0;
	NTSTATUS status = STATUS_SUCCESS;
	WDFREQUEST request;
	WDF_REQUEST_PARAMETERS params;
	unsigned length = 0, clear_queue = 1;

	port = WdfObjectGet_FSCC_PORT(WdfDpcGetParentObject(Dpc));
	
	if (port->wait_on_write) {
		do {
			status = WdfIoQueueRetrieveNextRequest(port->write_queue2, &request);
			if (!NT_SUCCESS(status)) return;
			WDF_REQUEST_PARAMETERS_INIT(&params);
			WdfRequestGetParameters(request, &params);
			length = (unsigned)params.Parameters.Write.Length;
			WdfRequestCompleteWithInformation(request, status, length);
		} while(clear_queue);
	}
}

VOID timer_handler(WDFTIMER Timer)
{
	struct fscc_port *port = 0;
	//UINT32 txcnt, tfcnt, rfcnt, rxcnt;

	port = WdfObjectGet_FSCC_PORT(WdfTimerGetParentObject(Timer));
	
	if (fscc_port_uses_dma(port)) {
		process_read(port);
		process_write(port);
	}
	else {
		fscc_fifo_read_data(port);
		process_read(port);
		process_write(port);
		fscc_fifo_write_data(port);
	}
}

/*
NTSTATUS EvtWdfInterruptDisable(WDFINTERRUPT Interrupt, WDFDEVICE AssociatedDevice)
{
	struct fsccxmc_port* port = 0;
	UINT32 h2coffset, c2hoffset;

	UNREFERENCED_PARAMETER(Interrupt);
	port = WdfObjectGet_FSCCXMC_PORT(AssociatedDevice);
	TraceEvents(TRACE_LEVEL_INFORMATION, TRACE_DRIVER, "CH%d: Interrupts disabled!\n", port->channel);

	h2coffset = 0x1 << port->channel;
	c2hoffset = 0x1 << (port->channel + 4);
	disable_channel_interrupts(port, (h2coffset | c2hoffset));

	return STATUS_SUCCESS;
}

NTSTATUS EvtWdfInterruptEnable(WDFINTERRUPT Interrupt, WDFDEVICE AssociatedDevice)
{
	struct fsccxmc_port* port = 0;
	UINT32 h2coffset, c2hoffset;

	UNREFERENCED_PARAMETER(Interrupt);
	port = WdfObjectGet_FSCCXMC_PORT(AssociatedDevice);
	TraceEvents(TRACE_LEVEL_INFORMATION, TRACE_DRIVER, "CH%d: Interrupts enabled!\n", port->channel);

	h2coffset = 0x1 << port->channel;
	c2hoffset = 0x1 << (port->channel + 4);
	enable_channel_interrupts(port, (h2coffset | c2hoffset));

	return STATUS_SUCCESS;

}
*/

void EvtInterruptDpc(WDFINTERRUPT interrupt, WDFOBJECT device)
{
	struct fscc_port* port = 0;
	UINT32 isr_value;
	unsigned using_dma = 0;

	UNREFERENCED_PARAMETER(interrupt);

	port = WdfObjectGet_FSCC_PORT(device);

	isr_value = port->last_isr_value;
	port->last_isr_value = 0;

	using_dma = fscc_port_uses_dma(port);
	// TODO 
	// DR_HI is not triggering at all. I've checked IMR, I've checked
	// framing mode and transparent mode, no DR_HI.
	// This creates a problem in transparent mode with DMA - there's no
	// mechanism to alert the waiting read request that new data has arrived.
	// This can be worked around by always using RLC with transparent mode.
	if (using_dma) {
		if (isr_value & RFE)
			fscc_dma_apply_timestamps(port);

		if (isr_value & (DR_HI | DR_FE | RFT | RFS | RFE))
			process_read(port);

		if (isr_value & (DT_FE | DT_HI | DT_STOP))
			process_write(port);
	}
	else {
		if (isr_value & (RFE | RFT | RFS | RFO | RDO)) {
			fscc_fifo_read_data(port);
			process_read(port);
		}

		if (isr_value & (TFT | TDU | ALLS)) {
			process_write(port);
			fscc_fifo_write_data(port);
		}

	}

	if (isr_value & (RFO | RDO | RFL | TDU))
		DbgPrint("Error! ISR: 0x%8.8x\n", isr_value);

	// TODO error handling for RDO, RFO, TDU, etc?


	if (isr_value & ALLS)
		WdfDpcEnqueue(port->alls_dpc);

	isr_alert_worker(port, isr_value);

	return;
}

NTSTATUS CreateInterruptNoResource(struct fscc_port* port)
{
	WDF_INTERRUPT_CONFIG  interruptConfig;
	WDF_OBJECT_ATTRIBUTES  interruptAttributes;
	NTSTATUS status;

	WDF_INTERRUPT_CONFIG_INIT(&interruptConfig, fscc_isr, EvtInterruptDpc);
	interruptConfig.ShareVector = WdfTrue;
	//interruptConfig.EvtInterruptEnable = EvtWdfInterruptEnable;
	//interruptConfig.EvtInterruptDisable = EvtWdfInterruptDisable;

	WDF_OBJECT_ATTRIBUTES_INIT(&interruptAttributes);
	WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&interruptAttributes, FSCC_PORT);

	status = WdfInterruptCreate(port->device, &interruptConfig, &interruptAttributes, &port->interrupt);
	if (!NT_SUCCESS(status)) {
		TraceEvents(TRACE_LEVEL_ERROR, TRACE_DEVICE, "WdfInterruptCreate failed %x\n", status);
	}
	return status;

}
# Memory Cap

The FSCC possess internal driver buffering that is required for DMA operation, and serves as a secondary buffering location for incoming data when operating in FIFO mode. This buffering is made up of X buffers of Y size, for both transmit and receive.

These have default values of 200 buffers of 256 bytes for TX and the same for RX. These default values can be adjusted after the card is installed, and the new modified values will take effect on the next reboot and thereafter until they are changed again. 

The default values can be adjusted by modifying the registry:
Number of transmit buffers: `HKEY_LOCAL_MACHINE\SYSTEM\CurrentControlSet\Enum\MF\PCI#VEN_18F7&DEV_00XXXXXXXXXXXXXXXXXXXX#Child0X\Device Parameters\TxNum`
Number of receive buffers: `HKEY_LOCAL_MACHINE\SYSTEM\CurrentControlSet\Enum\MF\PCI#VEN_18F7&DEV_00XXXXXXXXXXXXXXXXXXXX#Child0X\Device Parameters\RxNum`
Size of transmit buffers: `HKEY_LOCAL_MACHINE\SYSTEM\CurrentControlSet\Enum\MF\PCI#VEN_18F7&DEV_00XXXXXXXXXXXXXXXXXXXX#Child0X\Device Parameters\TxSize`
Size of receive buffers: `HKEY_LOCAL_MACHINE\SYSTEM\CurrentControlSet\Enum\MF\PCI#VEN_18F7&DEV_00XXXXXXXXXXXXXXXXXXXX#Child0X\Device Parameters\RxSize`

The limitations of these values are a minimum of 2 buffers, and the buffer size must be evenly divisble by 4. The maximum is based off your system, but higher maximums will not increase throughput and instead just prevent lost data from overflows caused by delays in software processing. The buffer size typically has no particular impact, except when using XREP to repeatedly transmit frames while in DMA mode. When using XREP to repeatedly transmit frames in DMA mode, the TxSize must be larger than the frame you wish to transmit. Otherwise, the sizes of the buffers can be any size and will allow the transmission and reception of frames larger or smaller than the size.

###### Support
| Code  | Version |
| ----- | ------- |
| fscc-windows | 3.0.2.x |

## Structure
```c
struct fscc_memory {
	UINT32 tx_size;
	UINT32 tx_num;
	UINT32 rx_size;
	UINT32 rx_num;
};
```

## Get
```c
FSCC_GET_MEMORY
```

###### Examples
```
#include <fscc.h>
...

struct fscc_memory memory;


DeviceIoControl(h, FSCC_GET_MEMORY,
				&memory, sizeof(memory),
				&memory, sizeof(memory),
				&tmp, (LPOVERLAPPED)NULL);
```

At this point `memory.tx_num`, `memory.tx_size`, `memory.rx_num`, and `memory.rx_size` would be set to their respective values.


## Set
```c
FSCC_SET_MEMORY
```

###### Examples
```
#include <fscc.h>
...

struct fscc_memory memory;

memory.tx_num = 200;
memory.tx_size = 256;
memory.rx_num = 200;
memory.rx_size = 256;

DeviceIoControl(h, FSCC_SET_MEMORY,
				&memory, sizeof(memory),
				NULL, 0,
				&tmp, (LPOVERLAPPED)NULL);
```


### Additional Resources
- Complete example: [`examples/memory.c`](../examples/memory.c)
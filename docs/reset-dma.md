# Reset DMA

There can be a scenario when the DMA controller will get into a state where it cannot recover. There are no known symptoms for this at this time, but this feature is made available as a last case resort. There is also no feedback to know if this actually resolves anything. This document will be updated when symptoms and resolutions are found.

** This IOCTL will reset the entire 'board'. Do not call this IOCTL lightly, and if you do, be prepared to completely reset every currently active port. **

###### Support
| Code | Version |
| ---- | ------- |
| fscc-windows | 3.0.2.x |


## Execute
```c
FSCC_RESET_DMA
```


###### Examples
```c
#include <fscc.h>
...

DeviceIoControl(h, FSCC_RESET_DMA,
                NULL, 0,
                NULL, 0,
                &temp, NULL);
```


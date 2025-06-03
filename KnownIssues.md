# Known Issues

## In DMA mode, XREP requires the transmitted message to be smaller than the TxBufferSize.
 
## In Windows 10 (and possibly other versions), if the computer goes to sleep/hibernates the interrupts never recover. Read/write may still work intermittently, but it'll be very slow. This can only be resolved by restarting the system. It is strongly suggested not to allow sleep/hibernate in systems with an FSCC installed.
# Known Issues

## XREP must be smaller that the TX_FIFO by at least 4 bytes (=<4092).
 
## In Windows 10 (and possibly other versions), if the computer goes to sleep/hibernates the interrupts never recover. Read/write may still work intermittently, but it'll be very slow. This can only be resolved by restarting the system. It is strongly suggested not to allow sleep/hibernate in systems with an FSCC installed.
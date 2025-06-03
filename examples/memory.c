#include <stdio.h>
#include <stdlib.h>
#include <Windows.h>
#include <fscc.h>

int main(int argc, char *argv[])
{
    HANDLE h = 0;
    DWORD tmp;
    struct fscc_memory memory;
	unsigned char handle_string[20];

	if(argc != 2)
	{
		printf("Usage: %s [port number]\n", argv[0]);
		return EXIT_FAILURE;
	}
	sprintf(handle_string, "\\\\.\\FSCC%d", atoi(argv[1]));
    h = CreateFile(handle_string, GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_EXISTING, 0, NULL);
    if (h == INVALID_HANDLE_VALUE) {
        fprintf(stderr, "CreateFile failed with %d\n", GetLastError());
        return EXIT_FAILURE;
    }
	
	memory.tx_num = 0;
	memory.tx_size = 0;
	memory.rx_num = 0;
	memory.rx_size = 0;
	DeviceIoControl(h, FSCC_GET_MEMORY,
                    &memory, sizeof(memory),
                    &memory, sizeof(memory),
                    &tmp, (LPOVERLAPPED)NULL);
	printf("Read: tx_num: %u tx_size: %u rx_num: %u rx_size: %u\n", memory.tx_num, memory.tx_size, memory.rx_num, memory.rx_size);
	
    memory.tx_num = 500;
	memory.tx_size = 256;
	memory.rx_num = 500;
	memory.rx_size = 256;
	printf("Trying to set: tx_num: %u tx_size: %u rx_num: %u rx_size: %u\n", memory.tx_num, memory.tx_size, memory.rx_num, memory.rx_size);

    DeviceIoControl(h, FSCC_SET_MEMORY,
                    &memory, sizeof(memory),
                    NULL, 0,
                    &tmp, (LPOVERLAPPED)NULL);
	
	memory.tx_num = 0;
	memory.tx_size = 0;
	memory.rx_num = 0;
	memory.rx_size = 0;
	DeviceIoControl(h, FSCC_GET_MEMORY,
                    &memory, sizeof(memory),
                    &memory, sizeof(memory),
                    &tmp, (LPOVERLAPPED)NULL);
	printf("Read: tx_num: %u tx_size: %u rx_num: %u rx_size: %u\n", memory.tx_num, memory.tx_size, memory.rx_num, memory.rx_size);

    CloseHandle(h);

    return 0;
}
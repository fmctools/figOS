// A USB reset of the board from the Mac (figos-board recover, esptool's retries): the serial channel can be dead while
// the firmware runs and control requests answer; re-enumerating brings it back without touching the chip.
// clang -framework IOKit -framework CoreFoundation usb-reenumerate.c -o usb-reenumerate
#include <CoreFoundation/CoreFoundation.h>
#include <IOKit/IOKitLib.h>
#include <IOKit/IOCFPlugIn.h>
#include <IOKit/usb/IOUSBLib.h>
#include <stdio.h>
#include <string.h>
int main(int c,char**v){
 CFMutableDictionaryRef m=IOServiceMatching("IOUSBHostDevice");
 io_iterator_t it; IOServiceGetMatchingServices(kIOMainPortDefault,m,&it); io_service_t s=0,x;
 while((x=IOIteratorNext(it))){CFNumberRef n=IORegistryEntryCreateCFProperty(x,CFSTR("idVendor"),0,0);int vv=0;if(n)CFNumberGetValue(n,kCFNumberIntType,&vv);if(vv==0x303a){s=x;break;}}
 if(!s){puts("no device");return 1;}
 IOCFPlugInInterface**pi; SInt32 sc; kern_return_t k=IOCreatePlugInInterfaceForService(s,kIOUSBDeviceUserClientTypeID,kIOCFPlugInInterfaceID,&pi,&sc);
 if(k){printf("plugin %x\n",k);return 1;}
 IOUSBDeviceInterface**d; (*pi)->QueryInterface(pi,CFUUIDGetUUIDBytes(kIOUSBDeviceInterfaceID),(LPVOID*)&d);
 kern_return_t o=(*d)->USBDeviceOpen(d); printf("open %x\n",o);
 k=(*d)->ResetDevice(d); printf("ResetDevice %x\n",k); k=(*d)->USBDeviceReEnumerate(d,0); printf("ReEnumerate %x\n",k);
 (*d)->USBDeviceClose(d); return k?1:0;}

import time
import serial.tools.list_ports as L

deadline = time.time() + 600
while time.time() < deadline:
    ports = [p.device for p in L.comports() if p.vid == 0x303a]
    if ports:
        print("PORT_READY", ports[0], flush=True)
        break
    time.sleep(5)
else:
    print("PORT_TIMEOUT_10MIN", flush=True)

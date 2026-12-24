#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""枚举非蓝牙串口"""
import serial.tools.list_ports

for p in serial.tools.list_ports.comports():
    if "Bluetooth" not in p.description and "蓝牙" not in p.description:
        print(p.device, "|", p.description)

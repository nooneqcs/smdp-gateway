.PHONY: demo-pcap trade-core demo-trade clean

DPDK_CFLAGS := $(shell pkg-config --cflags libdpdk)
DPDK_LIBS   := $(shell pkg-config --libs libdpdk)
CXXFLAGS    := -O2 -std=c++17 -Ibenchmark -Isrc

demo-pcap: benchmark/wire_tx benchmark/pcap_rx_verify2
	python3 benchmark/gen_ticks.py benchmark/ticks_simnow.bin
	cd benchmark && sudo ./wire_tx --no-pci --vdev=net_pcap0,tx_pcap=mirp_out.pcap -- ticks_simnow.bin
	cd benchmark && sudo ./pcap_rx_verify2 --no-pci --vdev=net_pcap0,rx_pcap=mirp_out.pcap --

trade-core: benchmark/trade_core
	./benchmark/trade_core 200000

demo-trade: benchmark/wire_tx
	bash benchmark/run_demo_trade.sh

benchmark/trade_core: benchmark/trade_core.cpp
	g++ -O2 -std=c++17 $< -o $@

benchmark/wire_tx: benchmark/wire_tx.cpp
	g++ $(CXXFLAGS) $(DPDK_CFLAGS) $< -o $@ $(DPDK_LIBS)

benchmark/pcap_rx_verify2: benchmark/pcap_rx_verify2.cpp
	g++ $(CXXFLAGS) $(DPDK_CFLAGS) $< -o $@ $(DPDK_LIBS)

clean:
	rm -f benchmark/wire_tx benchmark/pcap_rx_verify2 benchmark/trade_core

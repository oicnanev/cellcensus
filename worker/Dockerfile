FROM ubuntu:22.04

ENV DEBIAN_FRONTEND=noninteractive

# UHD/lime drivers
RUN apt update && apt install -y --no-install-recommends \
    --no-install-suggests \
    soapysdr-tools libsoapysdr-dev \
    soapysdr-module-lms7 \
    soapysdr-module-hackrf hackrf \
    soapysdr-module-rtlsdr \
    uhd-soapysdr \
    uhd-host libuhd-dev \
    # PSS/SSS search in vol/scripts/lte_pss.py
    python3-numpy \
    # build deps
    git cmake libfftw3-dev libmbedtls-dev libboost-program-options-dev libconfig++-dev libsctp-dev \
    libzmq3-dev libboost-system-dev libboost-test-dev libboost-thread-dev \
    g++ make pkg-config libpython2-dev swig libi2c-dev \
    libboost-program-options-dev libconfig++-dev libusb-1.0-0-dev swig \
    # libbladeRF build deps
    libcurl4-openssl-dev libedit-dev libncurses-dev \
    && rm -rf /var/lib/apt/lists/*

# libbladeRF from source: the Ubuntu 22.04 and Nuand PPA packages (2.4.1) predate
# bladeRF 2.0 firmware v2.6.0 / FPGA v0.16.0, whose RX metadata they mishandle.
# Release 2025.10 = libbladeRF 2.6.0, matching that firmware and FPGA. The FPGA
# image is loaded from the board's flash, so no bitstream is installed here.
RUN git clone --depth 1 --branch 2025.10 https://github.com/Nuand/bladeRF.git /tmp/bladeRF && \
    cd /tmp/bladeRF && git submodule update --init --depth 1 && \
    mkdir host/build && cd host/build && \
    cmake -DCMAKE_BUILD_TYPE=Release -DINSTALL_UDEV_RULES=OFF -DBUILD_DOCUMENTATION=OFF .. && \
    make -j`nproc` && make install && ldconfig && rm -rf /tmp/bladeRF


ENV UHD_IMAGES_DIR=/usr/share/uhd/images/

RUN uhd_images_downloader

# Get srsLTE, compile and install
RUN git clone https://github.com/srsran/srsRAN_4G

#COPY ./srsRAN_4G /srsRAN_4G

COPY sib_logger.patch rx_only.patch cell_search_ppm.patch bladerf_rx.patch pdcch_start_symbol.patch si_time_ra_0a.patch pdcch_crc_residual.patch ssb_exclude_nid2.patch asn1_ext_skip.patch /srsRAN_4G/

WORKDIR /srsRAN_4G/

# origin/master at 2024.12.25
# rx_only.patch: srsue never transmits and never retunes the LO for TX
# (required for half-duplex SDRs like HackRF, which share one LO)
# cell_search_ppm.patch: adds -p <ppm> frequency correction to cell_search
# bladerf_rx.patch: bladeRF plugin reads RX continuously, without metadata
# pdcch_start_symbol.patch: first OFDM symbol of a CORESET (needed for 5G SIB1 search spaces that start after symbol 0)
# pdcch_crc_residual.patch: CRC residual of a PDCCH candidate (diagnostic: recovers the RNTI of a DCI)
# ssb_exclude_nid2.patch: SSB search can skip given N_id_2 values (second cell on a carrier, nr_ssb_scan -m)
# asn1_ext_skip.patch: an ASN.1 extension longer than the known fields (>32 bits of newer-release content) is skipped
#   whole instead of left in the bit stream ("only supports unpacking up to 32 bits")
# si_time_ra_0a.patch: PDSCH time allocation of SI-RNTI in searchSpaceOtherSystemInformation (srsRAN: 'Row not implemented')
RUN git checkout ec29b0c1ff79cebcbe66caa6d6b90778261c42b8 && \
    git apply sib_logger.patch rx_only.patch cell_search_ppm.patch bladerf_rx.patch pdcch_start_symbol.patch si_time_ra_0a.patch pdcch_crc_residual.patch ssb_exclude_nid2.patch asn1_ext_skip.patch && \
    mkdir build && cd build && \
    cmake -DUSE_LTE_RATES=ON ../ && make -j`nproc` cell_search srsue srsran_rf_blade rrc_nr_asn1 && make install && \
    ldconfig

RUN cp /srsRAN_4G/build/lib/examples/cell_search /usr/bin/

# lte_sib_decoder: MIB/SIB decoder on libsrsran's PHY, replaces srsue in the scans
COPY sib_decoder/lte_sib_decoder.cc /srsRAN_4G/sib_decoder/
RUN g++ -O2 -std=c++14 -I/usr/local/include -I/srsRAN_4G/build/lib/include \
      /srsRAN_4G/sib_decoder/lte_sib_decoder.cc -o /usr/bin/lte_sib_decoder -L/usr/local/lib \
      -Wl,--start-group -lrrc_asn1 -lasn1_utils -lsrsran_phy -lsrsran_common -lsrslog -Wl,--end-group \
      -lsrsran_rf -lfftw3f -lmbedcrypto -lpthread -lm

# nr_ssb_scan: 5G NR SSB search + MIB (+ SIB1 with -1) on a capture (vol/scripts/nr_scan.py); nr_sib1_selftest
# checks the SIB1 decoder on srsRAN's own capture with a real SIB1 (README decision 64)
COPY sib_decoder/nr_ssb_scan.cc sib_decoder/nr_sib1.h sib_decoder/nr_sib1_selftest.cc /srsRAN_4G/sib_decoder/
RUN for p in nr_ssb_scan nr_sib1_selftest; do \
      g++ -O2 -std=c++14 -I/usr/local/include -I/srsRAN_4G/build/lib/include \
        /srsRAN_4G/sib_decoder/$p.cc -o /usr/bin/$p -L/usr/local/lib \
        -Wl,--start-group -lrrc_nr_asn1 -lasn1_utils -lsrsran_phy -lsrsran_common -lsrslog -Wl,--end-group \
        -lfftw3f -lmbedcrypto -lpthread -lm || exit 1; \
    done

# gsm_decoder: GSM BCCH decoder for wide captures (C++ port of vol/scripts/gsm_decode.py)
COPY sib_decoder/gsm_decoder.cc /srsRAN_4G/sib_decoder/
RUN g++ -O3 -std=c++14 /srsRAN_4G/sib_decoder/gsm_decoder.cc -o /usr/bin/gsm_decoder -lfftw3f -lpthread -lm

RUN mkdir /vol/

WORKDIR /vol

ENTRYPOINT ["bash", "-c", "cp /vol/helpers/uhd_images/*.bin /usr/share/uhd/images/ 2>/dev/null || true && bash"]
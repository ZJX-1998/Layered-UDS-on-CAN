/*
*********************************************************************************************************
*                                        dl_timing.c
* Description : Exact CAN bit timing calculation and native PCAN settings encoding.
*********************************************************************************************************
*/
#include "dl_backend.h"
#include <stdio.h>
#include <stdlib.h>
/*
*********************************************************************************************************
*                                        dl_calc_timing
* Description : Find an exact bitrate configuration with an acceptable sample-point error and prefer
*               more time quanta on ties.
* Parameters  : clock : [I] CAN controller input clock in hertz.
*               bitrate : [I] Target bit rate in bits per second.
*               sample : [I] Requested sample point in permille.
*               brp_max : [I] Maximum allowed bitrate prescaler.
*               tseg1_max : [I] Maximum allowed first timing segment in time quanta.
*               tseg2_max : [I] Maximum allowed second timing segment in time quanta.
*               out : [O] Destination for calculated bit timing and actual sample point.
* Return      : Zero on success; -1 if no acceptable timing exists.
* Notes       : None.
*********************************************************************************************************
*/
int dl_calc_timing(uint32_t clock, uint32_t bitrate, uint16_t sample,
	uint32_t brp_max, uint32_t tseg1_max, uint32_t tseg2_max, struct dl_bit_timing_t* out)
{
	// brp: Bitrate prescaler in time-quantum calculation.
	// tseg2: Number of time quanta in the second bit timing segment.
	// tq: Total time quanta per CAN bit.
	// tseg1: Number of time quanta in the first bit timing segment.
	// error: Native error indicator, completion error or timing deviation.
	// best: Best sample-point error found so far, in permille.
	// best_tq: Total time quanta of the current best timing candidate.
	uint32_t brp, tseg2, tq, tseg1, error, best = 11, best_tq = 0;
	if (!bitrate || bitrate > clock || sample < 500 || sample >= 1000) return -1;
	if (clock % bitrate) return -1;
	for (brp = 1; brp <= brp_max; brp++) {
		if ((clock / bitrate) % brp) continue;
		tq = clock / bitrate / brp;
		if (tq < 3 || tq > 1 + tseg1_max + tseg2_max) continue;
		for (tseg2 = 1; tseg2 <= tseg2_max && tseg2 + 1 < tq; tseg2++) {
			uint32_t actual; // Actual calculated sample point in permille.
			tseg1 = tq - 1 - tseg2;
			if (!tseg1 || tseg1 > tseg1_max) continue;
			actual = ((1 + tseg1) * 1000 + tq / 2) / tq;
			error = actual > sample ? actual - sample : sample - actual;
			if (error > 10 || error > best || (error == best && tq <= best_tq)) continue;
			best = error; best_tq = tq;
			*out = (struct dl_bit_timing_t){brp, tseg1, tseg2, actual};
		}
	}
	return best_tq ? 0 : -1;
}
/*
*********************************************************************************************************
*                                        dl_calc_classic
* Description : Calculate the SJA1000-style Classic CAN timing register value and actual sample point.
* Parameters  : bitrate : [I] Target bit rate in bits per second.
*               sample : [I] Requested sample point in permille.
*               btr : [O] Destination for encoded Classic CAN BTR register value.
*               actual : [O] Destination for actual sample point in permille.
* Return      : DL_OK on success; DL_INVALID_PARAM if timing cannot be represented.
* Notes       : None.
*********************************************************************************************************
*/
dl_status_t dl_calc_classic(uint32_t bitrate, uint16_t sample,
	uint16_t* btr, uint16_t* actual)
{
	struct dl_bit_timing_t t; // Calculated bit timing configuration.
	if (!btr || !actual || bitrate > 1000000 ||
		dl_calc_timing(8000000, bitrate, sample, 64, 16, 8, &t)) return DL_INVALID_PARAM;
	*btr = (uint16_t)(((t.brp - 1) << 8) | ((t.tseg2 - 1) << 4) | (t.tseg1 - 1));
	*actual = (uint16_t)t.sample;
	return DL_OK;
}
/*
*********************************************************************************************************
*                                        dl_calc_fd
* Description : Calculate nominal and data timing and format a PCAN-Basic CAN FD configuration string.
* Parameters  : nominal : [I] Nominal/arbitration bit rate in bits per second.
*               ns : [I] Nominal sample point in permille.
*               data : [I] Data-phase bit rate in bits per second.
*               ds : [I] Data-phase sample point in permille.
*               text : [O] Destination text buffer.
*               capacity : [I] Text buffer capacity in bytes.
* Return      : DL_OK on success; DL_INVALID_PARAM for invalid timing; DL_BUFFER_TOO_SMALL if the string
*               cannot fit.
* Notes       : None.
*********************************************************************************************************
*/
dl_status_t dl_calc_fd(uint32_t nominal, uint16_t ns,
	uint32_t data, uint16_t ds, char* text, size_t capacity)
{
	// n: Calculated nominal/arbitration bit timing.
	// d: Calculated data-phase bit timing.
	struct dl_bit_timing_t n, d;
	int len; // Formatted timing-string length returned by snprintf.
	if (!text || !capacity || nominal > 1000000 || data < nominal ||
		dl_calc_timing(80000000, nominal, ns, 512, 256, 128, &n) ||
		dl_calc_timing(80000000, data, ds, 32, 32, 16, &d)) return DL_INVALID_PARAM;
	len = snprintf(text, capacity, "f_clock=80000000,nom_brp=%u,nom_tseg1=%u,nom_tseg2=%u,nom_sjw=1,data_brp=%u,data_tseg1=%u,data_tseg2=%u,data_sjw=1",
		n.brp,n.tseg1,n.tseg2,d.brp,d.tseg1,d.tseg2);
	return len < 0 || (size_t)len >= capacity ? DL_BUFFER_TOO_SMALL : DL_OK;
}

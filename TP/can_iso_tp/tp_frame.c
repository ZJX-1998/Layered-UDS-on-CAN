/*
*********************************************************************************************************
*                                        CAN frame codec
* Description : Encodes and validates ISO-TP SF, FF, CF and FC-related frame lengths.
*               No state transitions or application callbacks.
*********************************************************************************************************
*/
#include "can_iso_tp_internal.h"
#include <string.h>

//--------------CAN frame helpers----------------
static const uint8_t dlc_len_table[] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 12, 16, 20, 24, 32, 48, TP_FD_CAN_DL_MAX}; // Lookup table mapping supported DLC codes to byte counts.
/*
*********************************************************************************************************
*                                        tp_can_dlc_to_length
* Description: Convert a CAN data length code into its wire payload length.
* Parameters : dlc : [I] CAN data length code.
* Return     : Payload byte count, or zero for an unsupported code.
* Notes      : None.
*********************************************************************************************************
*/
TP_INTERNAL uint8_t tp_can_dlc_to_length(uint8_t dlc)
{
	return (dlc < sizeof(dlc_len_table)) ? dlc_len_table[dlc] : 0;
}

//Find the smallest legal wire DLC for the required number of data bytes.
/*
*********************************************************************************************************
*                                        can_length_to_dlc
* Description: Choose the smallest supported CAN DLC that can contain a byte count.
* Parameters : len : [I] Byte count of the relevant data.
* Return     : DLC, or 0xff if the length cannot be represented.
* Notes      : None.
*********************************************************************************************************
*/
static uint8_t can_length_to_dlc(uint32_t len)
{
	uint8_t dlc; // CAN data length code.
	for (dlc = 0; dlc < sizeof(dlc_len_table); dlc++)
	{
		if (len <= dlc_len_table[dlc])
			return dlc;
	}
	return 0xff;
}

/*
*********************************************************************************************************
*                                        tp_can_id_valid
* Description: Validate a CAN identifier and its format attributes.
* Parameters : id : [I] CAN identifier and frame-format bits.
* Return     : 1 if valid; 0 otherwise.
* Notes      : None.
*********************************************************************************************************
*/
TP_INTERNAL int tp_can_id_valid(struct tp_can_id_t id)
{
#ifndef SUPPORT_CAN_FD
	if (id.is_fd)
		return 0;
#endif
	return id.is_extended <= 1 && id.is_fd <= 1 && !id.is_remote && !id.reserved &&
		id.id <= (id.is_extended ? 0x1fffffffu : 0x7ffu);
}


//Validate actual CAN format and data length before any codec reads the payload.
/*
*********************************************************************************************************
*                                        tp_can_frame_valid
* Description: Validate CAN frame metadata and DLC against the supported frame format.
* Parameters : msg : [I] CAN frame associated with the operation.
* Return     : 1 if valid; 0 otherwise.
* Notes      : None.
*********************************************************************************************************
*/
TP_INTERNAL int tp_can_frame_valid(const struct tp_can_frame_t* msg)
{
	return msg && tp_can_id_valid(msg->id) && msg->dlc > 0 &&
		msg->dlc <= TP_FD_CAN_DLC_MAX && (msg->id.is_fd || msg->dlc <= TP_CLASSIC_CAN_DLC_MAX) &&
		tp_can_dlc_to_length(msg->dlc) <= sizeof(msg->data);
}



/*
*********************************************************************************************************
*                                        tp_can_frame_equal
* Description: Compare two CAN frames, including the bytes represented by the DLC.
* Parameters : a : [I] First operand or storage range.
*              b : [I] Second operand or storage range.
* Return     : 1 if equal; 0 otherwise.
* Notes      : None.
*********************************************************************************************************
*/
TP_INTERNAL int tp_can_frame_equal(const struct tp_can_frame_t* a, const struct tp_can_frame_t* b)
{
	return can_id_equal(a->id, b->id) && a->dlc == b->dlc &&
		!memcmp(a->data, b->data, tp_can_dlc_to_length(a->dlc));
}

//Determine SF capacity from the selected lane CAN format and configured TX DLC.
/*
*********************************************************************************************************
*                                        tp_tx_single_frame_max_len
* Description: Determine the maximum N-SDU length for a single frame on the selected lane.
* Parameters : link : [I] Logical channel handle.
*              addressing_type : [I] Physical or functional addressing lane.
* Return     : Maximum payload size in bytes.
* Notes      : None.
*********************************************************************************************************
*/
TP_INTERNAL uint8_t tp_tx_single_frame_max_len(const can_iso_tp_link_t* link, tp_addressing_type_t addressing_type)
{
	struct tp_can_id_t id = addressing_type == TP_FUNCTIONAL ? link->config.address.functional_tx_id : link->config.address.physical_tx_id; // CAN identifier and frame-format attributes.
	return (id.is_fd && link->config.flow_control.tx_dlc > TP_CLASSIC_CAN_DLC_MAX) ?
		(uint8_t)(tp_can_dlc_to_length(link->config.flow_control.tx_dlc) - 2) : TP_SF_DL_SHORT_MAX;
}

//Choose legal DLC and apply TX padding only within the frame storage capacity.
/*
*********************************************************************************************************
*                                        tp_tx_finalize_frame_length
* Description: Set the transmitted DLC and write any required padding bytes.
* Parameters : link : [I] Logical channel handle.
*              msg : [I/O] CAN frame associated with the operation.
*              len : [I] Byte count of the relevant data.
* Return     : 1 on success; 0 if the length cannot be represented.
* Notes      : None.
*********************************************************************************************************
*/
TP_INTERNAL int tp_tx_finalize_frame_length(const can_iso_tp_link_t* link, struct tp_can_frame_t* msg, uint32_t len)
{
	uint8_t dlc = can_length_to_dlc(len); // CAN data length code.
	if (!len || len > sizeof(msg->data) || dlc == 0xffu)
		return 0;
	if (link->config.padding.tx_padding_mode == TP_TX_PADDING_PAD_TO_8 && dlc < TP_CLASSIC_CAN_DLC_MAX)
		dlc = TP_CLASSIC_CAN_DLC_MAX;
	msg->dlc = dlc;
	if (!tp_can_frame_valid(msg) || tp_can_dlc_to_length(dlc) < len)
		return 0;
	memset(&msg->data[len], link->config.padding.padding_byte, tp_can_dlc_to_length(dlc) - len);
	return 1;
}

//Check RX length policy independently from padding content.
/*
*********************************************************************************************************
*                                        tp_rx_short_length_valid
* Description: Check a received short frame against the configured DLC and padding policy.
* Parameters : link : [I] Logical channel handle.
*              frame_len : [I] CAN data-field length in bytes.
*              required : [I] Required byte count.
* Return     : 1 if valid; 0 otherwise.
* Notes      : None.
*********************************************************************************************************
*/
TP_INTERNAL int tp_rx_short_length_valid(const can_iso_tp_link_t* link, uint8_t frame_len, uint32_t required)
{
	if (link->config.padding.rx_padding_mode == TP_RX_PADDING_REQUIRE_PADDED)
		return frame_len == TP_CLASSIC_CAN_DL;
	if (link->config.padding.rx_padding_mode == TP_RX_PADDING_REQUIRE_OPTIMIZED)
		return frame_len == required;
	return frame_len == TP_CLASSIC_CAN_DL || frame_len == required;
}

/*
*********************************************************************************************************
*                                        tp_rx_padding_bytes_valid
* Description: Check optional received padding content beyond the meaningful data bytes.
* Parameters : link : [I] Logical channel handle.
*              msg : [I] CAN frame associated with the operation.
*              used_len : [I] Number of meaningful frame bytes before padding.
* Return     : 1 if accepted; 0 otherwise.
* Notes      : None.
*********************************************************************************************************
*/
TP_INTERNAL int tp_rx_padding_bytes_valid(const can_iso_tp_link_t* link, const struct tp_can_frame_t* msg,
	uint32_t used_len)
{
	uint8_t frame_len = tp_can_dlc_to_length(msg->dlc); // CAN frame data-field length in bytes.
	uint32_t i; // Iteration index for the current loop.
	if (link->config.padding.rx_padding_content == TP_RX_PADDING_CONTENT_IGNORE)
		return 1;
	for (i = used_len; i < frame_len; i++)
	{
		if (msg->data[i] != link->config.padding.rx_padding_byte)
			return 0;
	}
	return 1;
}

/*
*********************************************************************************************************
*                                        tp_tx_pack_single_frame
* Description: Encode the N-SDU as a normal-addressed SingleFrame.
* Parameters : link : [I] Logical channel handle.
*              msg : [O] Destination for the encoded CAN frame.
*              id : [I] CAN identifier and frame-format bits.
*              payload : [I] N-SDU payload bytes.
*              size : [I] Payload or storage size in bytes.
* Return     : 1 on success; 0 if it cannot be encoded.
* Notes      : None.
*********************************************************************************************************
*/
TP_INTERNAL int tp_tx_pack_single_frame(const can_iso_tp_link_t* link, struct tp_can_frame_t* msg,
	struct tp_can_id_t id, const uint8_t* payload, uint32_t size)
{
	uint8_t offset; // Byte offset into the structure, buffer or payload.
	memset(msg, 0, sizeof(*msg));
	msg->id = id;
	if (size <= TP_SF_DL_SHORT_MAX)
	{
		msg->data[0] = TP_PCI_SF | (uint8_t)size;
		offset = 1;
	}
	else
	{
		msg->data[0] = TP_PCI_SF;
		msg->data[1] = (uint8_t)size;
		offset = 2;
	}
	if (!size || size > sizeof(msg->data) - offset || !tp_tx_finalize_frame_length(link, msg, size + offset))
		return 0;
	memcpy(&msg->data[offset], payload, size);
	return 1;
}

//Encode the 12-bit or 32-bit FF_DL, then copy only the first-frame payload capacity.
/*
*********************************************************************************************************
*                                        tp_tx_pack_first_frame
* Description: Encode a FirstFrame using the appropriate 12-bit or extended length field.
* Parameters : link : [I] Logical channel handle.
*              msg : [O] Destination for the encoded CAN frame.
*              payload : [I] N-SDU payload bytes.
*              size : [I] Payload or storage size in bytes.
* Return     : Number of N-SDU bytes packed, or zero on failure.
* Notes      : None.
*********************************************************************************************************
*/
TP_INTERNAL uint32_t tp_tx_pack_first_frame(const can_iso_tp_link_t* link, struct tp_can_frame_t* msg,
	const uint8_t* payload, uint32_t size)
{
	uint8_t offset; // Byte offset into the structure, buffer or payload.
	uint32_t payload_len; // Number of actual N-SDU payload bytes in this frame.
	memset(msg, 0, sizeof(*msg));
	msg->id = link->config.address.physical_tx_id;
	//First frame: 12 bit or 32 bit FF_DL
	if (size <= TP_FF_DL_12BIT_MAX)
	{
		msg->data[0] = TP_PCI_FF | (uint8_t)(size >> 8);
		msg->data[1] = (uint8_t)size;
		offset = 2;
	}
	else
	{
		msg->data[0] = TP_PCI_FF;
		msg->data[2] = (uint8_t)(size >> 24);
		msg->data[3] = (uint8_t)(size >> 16);
		msg->data[4] = (uint8_t)(size >> 8);
		msg->data[5] = (uint8_t)size;
		offset = 6;
	}
	msg->dlc = link->config.flow_control.tx_dlc;
	if (!tp_can_frame_valid(msg) || tp_can_dlc_to_length(msg->dlc) <= offset)
		return 0;
	payload_len = tp_can_dlc_to_length(msg->dlc) - offset;
	if (size <= payload_len)
		return 0;
	memcpy(&msg->data[offset], payload, payload_len);
	return payload_len;
}

//Pack the requested SN and copy the next payload segment; return consumed bytes.
/*
*********************************************************************************************************
*                                        tp_tx_pack_consecutive_frame
* Description: Encode the next ConsecutiveFrame with the supplied sequence number.
* Parameters : link : [I] Logical channel handle.
*              msg : [O] Destination for the encoded CAN frame.
*              payload : [I] N-SDU payload bytes.
*              remaining : [I] Number of remaining N-SDU bytes.
*              sn : [I] Four-bit ConsecutiveFrame sequence number.
* Return     : Number of N-SDU bytes packed, or zero on failure.
* Notes      : None.
*********************************************************************************************************
*/
TP_INTERNAL uint32_t tp_tx_pack_consecutive_frame(const can_iso_tp_link_t* link, struct tp_can_frame_t* msg,
	const uint8_t* payload, uint32_t remaining, uint8_t sn)
{
	uint32_t max_len = tp_can_dlc_to_length(link->config.flow_control.tx_dlc); // Maximum payload length allowed for the current frame.
	uint32_t len; // Number of data bytes or desired payload length.
	if (max_len < 2 || max_len > sizeof(msg->data) || !remaining)
		return 0;
	max_len--;
	len = remaining > max_len ? max_len : remaining;
	memset(msg, 0, sizeof(*msg));
	msg->id = link->config.address.physical_tx_id;
	msg->data[0] = TP_PCI_CF | sn;
	if (!tp_tx_finalize_frame_length(link, msg, len + 1u))
		return 0;
	memcpy(&msg->data[1], payload, len);
	return len;
}

//Validate SF length encoding and return the application payload length and offset.
/*
*********************************************************************************************************
*                                        tp_rx_decode_single_frame
* Description: Decode and validate the SingleFrame payload length and offset.
* Parameters : link : [I] Logical channel handle.
*              msg : [I] CAN frame associated with the operation.
*              payload_offset : [O] Index of the first N-SDU data byte in the frame. Valid on
*                 successful decode.
* Return     : Payload byte count, or zero for an invalid frame.
* Notes      : None.
*********************************************************************************************************
*/
TP_INTERNAL uint8_t tp_rx_decode_single_frame(const can_iso_tp_link_t* link, const struct tp_can_frame_t* msg, uint8_t* payload_offset)
{
	uint8_t len; // Number of data bytes or desired payload length.
	uint8_t frame_len = tp_can_dlc_to_length(msg->dlc); // CAN frame data-field length in bytes.
	if (frame_len <= TP_CLASSIC_CAN_DL)
	{
		len = msg->data[0] & TP_PCI_SF_DL_MASK;
		*payload_offset = 1;
		if (len == 0 || len > TP_SF_DL_SHORT_MAX || frame_len < len + 1u ||
			!tp_rx_short_length_valid(link, frame_len, len + 1u))
			return 0;
	}
	else
	{
		len = msg->data[1];
		*payload_offset = 2;
		if (msg->data[0] != TP_PCI_SF || len <= TP_SF_DL_SHORT_MAX || can_length_to_dlc(len + 2u) != msg->dlc)
			return 0;
	}
	return len;
}

//Validate FF length encoding and capture the actual RX data length for subsequent CFs.
/*
*********************************************************************************************************
*                                        tp_rx_decode_first_frame
* Description: Decode the FirstFrame length and its data offset and RX_DL.
* Parameters : msg : [I] CAN frame associated with the operation.
*              payload_offset : [O] Index of the first N-SDU data byte in the frame. Valid on
*                 successful decode.
*              rx_dl : [O] Destination for the FirstFrame data-field length.
* Return     : Total N-SDU length in bytes, or zero for invalid encoding.
* Notes      : None.
*********************************************************************************************************
*/
TP_INTERNAL uint32_t tp_rx_decode_first_frame(const struct tp_can_frame_t* msg, uint8_t* payload_offset, uint8_t* rx_dl)
{
	uint8_t frame_len = tp_can_dlc_to_length(msg->dlc); // CAN frame data-field length in bytes.
	uint32_t total_len; // Total announced N-SDU length.
	*payload_offset = 2;
	if (frame_len < TP_CLASSIC_CAN_DL)
		return 0;
	total_len = (uint32_t)(msg->data[0] & TP_PCI_FF_DL_HIGH_MASK) * 256u + msg->data[1];
	if (total_len == 0)
	{
		total_len = ((uint32_t)msg->data[2] << 24) |
			((uint32_t)msg->data[3] << 16) |
			((uint32_t)msg->data[4] << 8) | msg->data[5];
		*payload_offset = 6;
		if (total_len <= TP_FF_DL_12BIT_MAX)
			return 0;
	}
	//ISO 15765-2:2016/2024, 9.6.3.1: Normal addressing minimum FF_DL.
	if (total_len < (uint32_t)(frame_len == TP_CLASSIC_CAN_DL ? TP_CLASSIC_CAN_DL : frame_len - 1u))
		return 0;

	*rx_dl = frame_len;
	return total_len;
}

//Nonfinal CFs must preserve RX_DL; the final CF follows the configured final-frame padding policy.
/*
*********************************************************************************************************
*                                        tp_rx_validate_cf_length
* Description: Validate ConsecutiveFrame length and padding for the remaining N-SDU.
* Parameters : link : [I] Logical channel handle.
*              msg : [I] CAN frame associated with the operation.
*              rx_dl : [I] Receive data-field length established for the transfer.
*              remaining : [I] Number of remaining N-SDU bytes.
*              payload_len : [O] Number of N-SDU data bytes present in the frame. Valid on successful
*                 validation.
* Return     : 1 if valid; 0 otherwise.
* Notes      : None.
*********************************************************************************************************
*/
TP_INTERNAL int tp_rx_validate_cf_length(const can_iso_tp_link_t* link, const struct tp_can_frame_t* msg,
	uint8_t rx_dl, uint32_t remaining, uint32_t* payload_len)
{
	uint8_t frame_len = tp_can_dlc_to_length(msg->dlc); // CAN frame data-field length in bytes.
	if (!remaining || frame_len < 2 || frame_len > rx_dl)
		return 0;
	if (remaining > (uint32_t)(rx_dl - 1u))
	{
		//All non-final CFs must have exactly RX_DL bytes.
		if (frame_len != rx_dl)
			return 0;
		*payload_len = rx_dl - 1u;
	}
	else
	{
		if (remaining > (uint32_t)(frame_len - 1u) ||
			(frame_len > TP_CLASSIC_CAN_DL && can_length_to_dlc(remaining + 1u) != msg->dlc))
			return 0;
		if (frame_len <= TP_CLASSIC_CAN_DL && !tp_rx_short_length_valid(link, frame_len, remaining + 1u))
			return 0;
		*payload_len = remaining;
	}
	return 1;
}

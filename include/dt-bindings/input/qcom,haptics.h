/* SPDX-License-Identifier: (GPL-2.0-only OR BSD-2-Clause) */

#ifndef _DT_BINDINGS_INPUT_QCOM_HAPTICS_H
#define _DT_BINDINGS_INPUT_QCOM_HAPTICS_H

/*
 * Actuator types driven by the haptics module
 */
#define QCOM_HAPTICS_ACTUATOR_LRA		0
#define QCOM_HAPTICS_ACTUATOR_ERM		1

/*
 * Auto resonance detection modes of the LRA
 *
 * QCOM_LRA_AUTO_RES_MODE_QWD detects the quarter wave of the actuator,
 * QCOM_LRA_AUTO_RES_MODE_ZXD_EOP detects the zero crossing at the end of
 * a period. The mode depends on the actuator.
 */
#define QCOM_LRA_AUTO_RES_MODE_QWD		0
#define QCOM_LRA_AUTO_RES_MODE_ZXD_EOP		1

/*
 * Play modes of the haptics module
 *
 * QCOM_HAPTICS_PLAY_MODE_DIRECT drives the actuator at the resonance
 * frequency with the drive voltage, QCOM_HAPTICS_PLAY_MODE_BUFFER plays
 * the waveform buffer of the module.
 */
#define QCOM_HAPTICS_PLAY_MODE_DIRECT	0
#define QCOM_HAPTICS_PLAY_MODE_BUFFER	1

/*
 * Shape of the waveform driven into the actuator
 */
#define QCOM_HAPTICS_WAVE_SHAPE_SINE	0
#define QCOM_HAPTICS_WAVE_SHAPE_SQUARE	1

/*
 * High impedance options of the auto resonance detection
 */
#define QCOM_HAPTICS_LRA_HIGH_Z_NONE	0
#define QCOM_HAPTICS_LRA_HIGH_Z_OPT1	1
#define QCOM_HAPTICS_LRA_HIGH_Z_OPT2	2
#define QCOM_HAPTICS_LRA_HIGH_Z_OPT3	3

#endif

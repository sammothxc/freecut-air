/*
 * dial.c
 *
 * Driver for 3 analog dials, connected as follows:
 *
 * Upstream FreeExpression assumed size/speed/pressure on ADC0/1/2. This
 * Expression V1 is wired differently (see dial_poll): PF1 = dial power
 * (output, high), speed = ADC0, pressure = ADC2 / ADC0. The size dial isn't
 * read (it's an encoder on some machines, and unused).
 *
 * This file is part of FreeExpression.
 *
 * https://github.com/thetazzbot/FreeExpression
 *
 * FreeExpression is free software: you can redistribute it and/or modify it
 * under the terms of the GNU General Public License version 2.
 *
 * FreeExpression is distributed in the hope that it will be useful, but WITHOUT
 * ANY WARRANTY; without even the implied warranty of MERCHANTABILITY
 * or FITNESS FOR A PARTICULAR PURPOSE. See the GNU General Public
 * License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with FreeExpression. If not, see http://www.gnu.org/licenses/.
 *
 */

#include <avr/interrupt.h>
#include <avr/io.h>
#include <inttypes.h>
#include <stdio.h>
#include "keypad.h"
#include "dial.h"
#include "timer.h"
#include "display.h"

// On this Expression V1 (as found on the hackaday "Dial Weirdness" log and
// confirmed by experiment), the dials only get power when PF1 is driven high,
// and they are chained: PF1 feeds the speed pot, whose wiper (ADC0) also feeds
// the top of the pressure pot, whose wiper is ADC2. So
//   speed    = ADC0 / full scale
//   pressure = ADC2 / ADC0      (unreadable with the speed dial at its minimum)
// Full scale is ~113 rather than 255: there's resistance ahead of the pots.

#define DIAL_FULL_SCALE		113		// ADC0 with the speed dial at maximum

// The pressure pot loads the speed pot's wiper, so speed readings aren't
// linear: its 5 positions read about 2, 17, 29, 48, 112 (measured, and a
// loaded-divider fit). Boundaries sit halfway between neighbours.
static const uint8_t speed_bounds[4] = { 10, 23, 38, 80 };
#define DIAL_MIN_FOR_RATIO	12		// below this ADC0, pressure can't be read
#define DIAL_POSITIONS		5		// dial positions, mapped onto levels 2, 4, 6, 8, 10
#define DIAL_HOLD_POLLS		5		// a new level must hold this many polls (200 ms)

static uint16_t avg[3];				// smoothed readings, x16, indexed by ADC channel
static uint8_t level[2];			// current speed, pressure levels (0 = unknown)
static uint8_t candidate[2], held[2];

static uint8_t adc_read( uint8_t ch )
{
	ADMUX = (1 << ADLAR) | (1 << REFS0) | ch;
	ADCSRA |= (1 << ADSC);			// discard the first conversion after switching
	while( ADCSRA & (1 << ADSC) ) ;
	ADCSRA |= (1 << ADSC);
	while( ADCSRA & (1 << ADSC) ) ;
	return ADCH;
}

// Shows a dial change on the display, so it's clear the dial was read.
static void dial_show( const char *what, int value )
{
	char s[24];
	sprintf( s, "%s: %d", what, value );
	display_puts( s );
}

// Snaps a 0..full fraction to the nearest of the dial's 5 positions, then maps
// position n (1-5) to level 2n, spanning the whole 1-10 range. Snapping first
// keeps a position from sitting on a boundary between two levels. The +/- keys
// reach level 1 and the odd levels.
static uint8_t to_level( uint16_t num, uint16_t full )
{
	if( num > full ) num = full;
	uint8_t pos = (uint8_t)((num * (DIAL_POSITIONS - 1) + full / 2) / full);	// 0..4
	return 2 * (pos + 1);
}

// Applies a dial's level once it has been stable for DIAL_HOLD_POLLS polls.
static uint8_t settle( uint8_t i, uint8_t now )
{
	if( now != candidate[i] ) { candidate[i] = now; held[i] = 0; return 0; }
	if( held[i] < DIAL_HOLD_POLLS ) held[i]++;
	if( held[i] < DIAL_HOLD_POLLS || now == level[i] ) return 0;
	uint8_t first = level[i] == 0;
	level[i] = now;
	return first ? 1 : 2;			// 1 = power-up reading, 2 = the dial was turned
}

void dial_poll( void )
{
	// Smooth: avg += (reading*16 - avg) / 4
	for( uint8_t ch = 0; ch <= 2; ch += 2 ) {
		uint16_t r = (uint16_t)adc_read( ch ) << 4;
		avg[ch] = avg[ch] ? avg[ch] + ((int16_t)(r - avg[ch]) >> 2) : r;
	}
	uint16_t speed_raw = avg[0] >> 4, press_raw = avg[2] >> 4;

	uint8_t pos = 0;
	while( pos < 4 && speed_raw >= speed_bounds[pos] ) pos++;
	uint8_t r = settle( 0, pos == 4 ? 9 : 2 * (pos + 1) );	// speed tops out at 9
	if( r ) {
		timer_set_stepper_speed( level[0] );
		keypadSet_Speed_state( );	// so that the +/- keys follow the speed setting
		if( r == 2 ) dial_show( "Speed", level[0] );
	}
	if( speed_raw >= DIAL_MIN_FOR_RATIO ) {
		r = settle( 1, to_level( press_raw, speed_raw ) );
		if( r ) {
			timer_set_pen_pressure( level[1] );
			keypadSet_Pressure_state( );
			if( r == 2 ) dial_show( "Pressure", level[1] );
		}
	} else {
		held[1] = 0;				// speed at minimum: pressure unreadable, keep it
	}
}

void dial_init( void )
{
	/*
	REFS1 REFS0 Voltage Reference Selection(1)
	0 0 AREF, Internal VREF turned off
	0 1 AVCC with external capacitor at AREF pin
	*/
	// DIDR0 = 0x7;  // disable digital input buffers on ADC0 to ADC2 --- mostly for current consumption though, potentiometers are low in impedance so it doesn't matter  
	DDRF |= (1 << PF1);		// PF1 powers the dials
	PORTF |= (1 << PF1);
    ADMUX = (1 << ADLAR) | (1 << REFS0);  // 8 bit read mode, left justified result -- read only ADCH, using VCC for ADCref
    ADCSRA = (1 << ADEN) | (1 << ADSC) | (1 << ADPS2) | (1<<ADPS1) |(1<<ADPS0); // Enable ADC, set ADC clock pre-scaler to 128 and start a conversion
}

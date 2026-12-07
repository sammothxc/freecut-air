/*
 * main.c
 * 
 * Freecut Air firmware, main program (forked from FreeExpression)
 *
 * This source original developed by  https://github.com/Arlet/Freecut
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

#include <avr/io.h>
#include <avr/interrupt.h>
#include <avr/wdt.h>
#include <inttypes.h>
#include <stdio.h>

#include "usb.h"
#include "keypad.h"
#include "timer.h"
#include "stepper.h"
#include "cli.h"
#include "flash.h"
#include "version.h"
#include "dial.h"
#include "hpgl.h"
#include "display.h"
#include "serial.h"
void setup(void);


void setup(void)
{
	// Watchdogging disabled -- No use while debugging / testing 
	//wdt_enable( WDTO_30MS );
	keypad_init( );
	display_init();
	usb_init();
	timer_init( );
	stepper_init( );
	flash_init( );
	hpgl_init();
	dial_init( );
		
	sei();					// Start interrupts -- Motors will home immediately following this
	
	msleep(100);
	
	display_puts((char *)VERSION);	// stays on screen until a key message replaces it
	
	usb_puts("\f");
	usb_puts(VERSION);
	usb_puts("\r\n");

}


int main( void )
{
	setup();
	display_update();
    while( 1 )
    {
        cli_poll( ); // polls ready bytes from USB  and processes them
		wdt_reset( );
		if( flag_25Hz )
		{
			flag_25Hz = 0;
			
			serial_tick( ); // lets input switch between USB and WiFi ports
			dial_poll( );  // polls the dials and processes their state
			keypad_poll( ); // polls the keypad and executes functions

			// Redraw the speed/pressure bars when either changes, whether from a
			// dial, the +/- keys or a job's VS/FS. (Redrawing every tick is slow.)
			static int shown_speed = -1, shown_pressure = -1;
			int sp = timer_get_stepper_speed( ), pr = timer_get_pen_pressure( );
			if( sp != shown_speed || pr != shown_pressure )
			{
				shown_speed = sp;
				shown_pressure = pr;
				display_update( );
			}

		}
		if( flag_Hz )
		{
			flag_Hz = 0;
		}
    }
	//return 0;
}

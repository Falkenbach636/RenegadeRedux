/*
**	Command & Conquer Renegade(tm)
**	Copyright 2025 Electronic Arts Inc.
**
**	This program is free software: you can redistribute it and/or modify
**	it under the terms of the GNU General Public License as published by
**	the Free Software Foundation, either version 3 of the License, or
**	(at your option) any later version.
**
**	This program is distributed in the hope that it will be useful,
**	but WITHOUT ANY WARRANTY; without even the implied warranty of
**	MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
**	GNU General Public License for more details.
**
**	You should have received a copy of the GNU General Public License
**	along with this program.  If not, see <http://www.gnu.org/licenses/>.
*/

#pragma once

#include <string>

/*
** Unattended multiplayer tests; nothing here runs without its environment variables.
**
** Client, together with --capture-map <map> --capture-play <seconds> --capture-out <dir>:
**   OPENW3D_NET_TEST="join <ip>:<port>"     joins that server instead of starting a practice game
**   OPENW3D_NET_TEST="host"                 hosts a LAN game on the map (game settings: OPENW3D_NET_TEST_CONFIG, below Data)
**   OPENW3D_NET_TEST_NAME=<nickname>
**   OPENW3D_PLAY_INPUT="<second> <key> <0..1>; ... [; <second> loop]"   keys: forward back left right turnleft
**       turnright vturnleft vturnright fire fire2 jump action reload next
**   OPENW3D_PLAY_SAVE="<second> <file>"     saves a single player game (file: below Data)
**   OPENW3D_PLAY_LEVELS="<map>;<map>;..."   plays these levels after the first one, in the same session
**   OPENW3D_PLAY_SHOTS="<first second> <step> <count>"   pictures play_000.tga ... in the output folder
** Server (dedicated, or the host):
**   OPENW3D_NET_TEST_SERVER="<second> vehicle <preset>; <second> blast <explosion>; <second> console <command>; ..."
**       seconds from the start of the first game; vehicle: one for each player on foot, who gets in
** Any of them:
**   OPENW3D_NET_TEST_LOG=<file>             once a second: bandwidth, and where every soldier and vehicle is
*/
namespace NetTest
{
	bool	Wanted(void);
	void	Start(const char *map_name);
	void	Play_Step(double seconds, const char *out_dir);
	bool	Next_Level(std::string &map_name);
	void	Think(void);
}

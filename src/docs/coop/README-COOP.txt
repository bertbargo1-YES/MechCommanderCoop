####################################
 ##################################
  ################################

########                    ########
 ########                  ########
  ########                ########
   ########              ########
    ########            ########
     ########          ########
      ########        ########
       ########      ########
        ########    ########
         ########  ########
          ################
           ##############
            ############
             ##########
              ########
               ######
                ####
                 ##


MECHCOMMANDER GOLD COOP MOD

INTRO
Bert Bargo here and thank you for downloading the MechCommander Gold Coop mod!
The mod is a fork of RevenantBob's MechCommander Redux!

https://github.com/RevenantBob/MechCommanderRedux

Without RevenantBob's work, this mod would never play as good as it does! Thank you, RevenantBob!

This started as a personal project for my exclusive use amongst me and my friends, but I thought I would share it with the broader community as well.
This game is basically 30 years old, and I can confirm it will run on pretty much any PC. Even your microwave. So long as it has a light in it.


!DISCLAIMER!
I want to say up front that this project has been entirely coded by an AI agent.
I won't say which agent I used as I am not sponsored by any company. This is a free, fan project for the enjoyment of giant stompy enthusiasts.
I'm a 40-year-old fan who doesn't have the time to learn all the necessary C++ and write ~20,000 lines of functioning code after working all day and caring for my family.
For what it's worth, I am personally authoring this readme.

If you take umbrage with AI coding, I completely understand: Godspeed.


SYSTEM REQUIREMENTS
- Windows 10 or 11, 64-bit. 7 or 8 might work...? YMMV.
- A copy of MechCommander Gold (1999) on EACH player's PC: the folder that contains SYSTEM.CFG and MCX.EXE. The mod reads data from these files and never modifies them.
- All players must use the SAME version of the mod and the game. Different versions cannot play together.


STARTUP INSTRUCTIONS
Setting up multiplayer is fairly simple and only requires minimal Jank.
Jank, but minimal Jank.

- You will need a base installation of MechCommander Gold somewhere on your PC, and you will obviously need to extract this co-op mod's directory.
    o In this directory are 3 relevant .bat files: Host-Coop-Game, Join-Coop-Game, and Collect-Logs.
    o Upon running the relevant .bat file (Host/Join), it will ask you for your MechCommander Gold location.
    o You can drag and drop your opened MechCommander Gold directory onto the .bat's window, or you can simply paste the directory's location like:
      C:\Program Files\MicroProse\MechCommander Gold, etc. Personally, I simply drag and drop the open directory onto the window.
    o Next, the program will ask the host how many players are participating: 2-3.
    o After your decision, it will ask for the names of each player, exactly as they are supposed to appear. This IS case sensitive: Mike, Alice, xx_EdgeMan69.
     (Player names can only be 15 characters long!)
    o Next, the host picks two options. Pressing Enter keeps the choice shown in brackets.
      Drop zones:
        C = co-op: three full lances of four, each player with their own lance, near the mission's own drop zones. Dropweights are unchanged (aside from two specific missions).
        B = base game: only the drop slots the mission had in single player, at its own zones. Any player may fill any free slot, first come, first served.
      Enemy airstrikes:
        C = the Clan's own airstrike (a strafing run, 5 damage a hit), small circle, as in single player.
        P = the players' artillery instead (the player's arty strike, 20 damage per hit), large circle.
    o Finally, it will ask if you want to start a new campaign or resume an old one.
    o The game will launch into a lobby and wait for your guest(s) to arrive!

  !! YOU WILL NEED TO PORT FORWARD TCP port 28800 on your firewalls/routers in order to connect !!
	If you do not, the guests will not be able to connect and there will likely just be a black screen at launch.

- The guest's setup is very similar to the host:
	o Paste your game installation directory or drag the open folder onto the launched .bat window
	o Enter your name exactly as it appears on the guest list: since the host is Mike, you would type Alice or xx_EdgeMan69
	o Enter your host's IP address

- The game will launch,  the guests will connect to the host, and that's it! The game will take you to the briefing/deployment screen of Mission 0101 of the base campaign!
- The host can duck out to the main menu to save, load, adjust their interface resolution, adjust difficulty, start a new original/expansion campaign, or quit the game. The clients will quit when the host quits.
- Guests can quit to the main menu to adjust their hotkeys and their interface's resolution.
- The host CAN change the campaign's difficulty in the preferences! These options are precisely how vanilla MechCommander Gold's difficulty functions:

	o Easy increases player accuracy and damage to 125%, and it cuts the enemy's accuracy and damage to 50% on both. Ideal for a very casual romp.
	o Regular is that cream: pure vanilla.
	o Hard increases enemy gunnery skill by 25% and enemy damage by 10%.

- If there is a crash, please have the affected player run the Collect-Logs.bat. That will gather the game's logs and put them into a zip on the desktop.
- Saves and game logs are saved in:
	C:\Users\<you>\AppData\Roaming\MechCommanderCoop\
	or
	%APPDATA%\MechCommanderCoop\

- There is only one Autosave at all times. The host should manually save frequently! Or don't!
	o The host will leave lobby back and go to the main menu where they can save and load as normal.
	o After you quit and are ready to play again, in the host.bat file, make sure you select option C (for Continue) when prompted to continue your previous campaign with the same named players as before.
	o During session two, once MIS0101 loads, the host will go to the main menu and the saves will be right there under Load Game.


!CHANGES!
Both the original and expansion campaigns are now a 2-3 player experience. I have not tweaked enemy AI or increased enemy forces in any way to account for more players.
The only balance change is having 3 full lances available to drop for every mission. You will still have the same drop weight as the base campaign.
    However! I made two exceptions: MIS0401, is up from 15 to 50 tons, and MCX0302, from 70 to 75 tons. It's not fair for the guests to watch the host play a solo mission or be confined to a Savannah Master.
Drop locations are the same as vanilla except for maps that only field 1 or 2 drop zones.
For the missions with only 1-2 drop zones, I made sure all 3 modified drop zones would be as close to the original drop zone as possible.
Otherwise, the drop zones reflect the base game's locations.

Each player is assigned one of the three lances in the case of 3 players.
If there are only 2 players, the host is assigned to the first lance, player 2 is assigned to lance 3, and they both split lance 2 in half for six mechs total.
All players can freely edit their mechs in the lab in real time. Only the host can buy or sell anything: mechs, vehicles, pilots and components. Guests can still browse the shops, so ask the host to buy what you need.
The company wallet is shared amongst all the players.
Only the host can deploy airstrikes, etc, during missions to prevent overlap.

The host distributes mechs to the guests by holding left Shift and right-clicking on a mech/vehicle in the deployment screen or in the mechlab.
All salvaged mechs are assigned to the host after a mission completes. From the mech bay, the host can hold Shift and tap right-click to cycle the mech to the desired guest.

There is text chat available in the lobby, but during the mission, the chat tab has been replaced by the salvage screen.
Players will need some means of voice communication to communicate during a mission. 'Do you guys not have phones??'
If people want text chat, I'm sure I could add it.

I have added RANGE RINGS! Hold Q on the battlefield to see short, medium, and long ranges around your selected mechs. Very useful for optimal positioning!

Map Ping: Hold Shift and right click the minimap to place a number of dots to draw attention to something. I don't think there are enough dots for an 8 = D, though. 

The host can pause the game with the ~ key in case someone needs to step away.

During a mission, the host and guests can swap mechs.
Hold CTRL + ALT and then tap F1/2/3 for the desired target player then click on your mech's portrait on the bar, or your mech on the battlefield. You can only give units, not take.
    "But Bert, that's kind of awkward holding Ctrl + Alt down there and then reaching across the keyboard for the F2 button!"
Yes, that is by design. I don't want any mishaps or accidental mech transfers during gameplay.
It's more of a courtesy/backup feature in case disaster strikes and a player loses most/all of their mechs during a mission, or someone crashes and you don't want to control 8 units.


VEHICLES
I've decided to add actual combat vehicles for purchase and use!
Vehicles have fixed loadouts, vehicles are slow (especially going up hills!), and most vehicles are pretty fragile.
Therefore, player vehicles have a flat 30% bonus to ammunition and a 15% increase to their firing rate to help offset their downsides.
With vehicles, instead of dealing with pilot wounds, there is an all-or-nothing flat-out 40% death chance.
If the vehicle explodes, there's a 60% chance your pilot will survive! But it's still risky stuff. Don't jeopardize your vehicles if you take them!
Repair/Ammo trucks are persistent now! They will carry through between missions, but you can't repair them. These trucks aren't crucial to win, but they might be convenient!
Repair/Ammo trucks are only available in the first mission of every operation.
Refit and ammo trucks serve every friendly unit: other players' units, allies and captured ones. 
Vehicles unlock as the campaign goes on, and a few are offered for one mission only. Vehicles that are still locked show in the shop too.


BASIC TROUBLESHOOTING
- If a "Co-op could not start" message displays on the host, it will give a reason: a name not matching, the game folder, a missing file, etc. Fix it and run Host-Coop-Game.bat again.
- The game shows the ordinary multiplayer lobby instead of the campaign: the names do not match, or a player has a different version of this mod. Remember: player names are case sensitive.
- The screen stays black/a friend cannot connect or find the game: check port 28800 is open, check the firewall/port forwarding, and ensure the host actually launched the game.
  If Windows asks about the firewall, allow MCRedux-COOP.exe through.
- Black or missing graphics, or MechCommander Gold not found error message: the folder you designate to MechCommander Coop must contain SYSTEM.CFG. If it still wont load, check Mechcommander Redux linked at the top.
- To report a problem, run the Collect-Logs.bat and send me the zip it creates.


IN CLOSING
Thanks for trying MechCommander Gold Coop!
I hope you have fun Smoking Jags with your friends!
All the best!




LEGAL
MechCommander Redux and the MechCommander co-op mod are unofficial, non-commercial fan projects.
They are not affiliated with, endorsed by, or sponsored by Microsoft, FASA Interactive, MicroProse, Catalyst Game Labs, or any other holder of the MechCommander, BattleTech or MechWarrior trademarks and copyrights.
MechCommander, BattleTech, MechWarrior and all related names, logos and artwork are trademarks or registered trademarks of their respective owners. No game data is included here: you need your own copy of MechCommander Gold.

SDL3.dll is the SDL library (zlib license): see LICENSE-SDL3.txt.

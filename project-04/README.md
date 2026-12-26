1. Project Name: MR. BOMBASTIC — Maze Solver Robot

   An ESP32 line follower and line-maze solver built for Data Structure Analysis (CPEP211A) at the University of Bohol, December 2026.

   - Video of the robot running: https://youtube.com/shorts/8Ek9zphc0IA
   - Full report: [MR-BOMBASTIC-Maze-Solver-Report-Justol.pdf](MR-BOMBASTIC-Maze-Solver-Report-Justol.pdf)
   - Code: [maze_robot_wifi.ino](maze_robot_wifi.ino)

2. What it does

   The robot runs three track levels. On Level 1 it follows a single curvy line to the black finish square. On Levels 2 and 3 it explores the maze with the left-hand rule and records every junction decision as L, S, R or B. Each time it backs out of a dead end, the detour is folded into one turn, so the record is already the shortest path when it reaches the finish. In the second run it drives that path faster.

   The robot also hosts its own Wi-Fi page. From a phone you can pick the level, start and stop a run, see the explored and shortest paths, and draw a 10 × 10 maze whose shortest path is found with breadth-first search.

3. Built with

* ESP32-32D DevKit, programmed in C++ (Arduino)
* Erovoutika 16-channel IR line sensor (read through its 16:1 multiplexer)
* MPU6050 gyroscope over I2C
* L298N motor driver and two N20 6 V gear motors
* 3S 11.1 V LiPo battery, with a buck converter for the 3.3 V rail

4. Features

* PD line following every 5 ms, using a weighted line position from 0 to 14 000
* Junction, finish and dead-end detection from regions of the sensor arc, confirmed by rolling forward a short distance
* Gyro-timed 90° and 180° turns, and gyro heading hold while crossing junctions
* Path stored as a stack and shortened on the fly, then read as a queue in the fast run
* Phone control page and Maze Mapper with breadth-first search, saved in flash
* Level select with the BOOT button and LED status signals

   Pins: sensor select S0–S3 on GPIO 16–19 and signal on GPIO 34; L298N ENA 25, IN1 26, IN2 27, ENB 13, IN3 32, IN4 33; MPU6050 SDA 21, SCL 22.

5. What I learned

* Powering a robot safely: setting a buck converter with a multimeter, keeping a common ground and 3.3 V logic levels
* Calibrating an analog sensor array and tuning a PD controller on a real track
* Using stacks, queues and breadth-first search in a working program
* Troubleshooting wiring, uploads and sensors with a multimeter and the Serial Monitor

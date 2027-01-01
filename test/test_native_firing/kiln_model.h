/*
** Rough thermal model of an electric kiln, for the host firing simulation only.
**
** Two lumped nodes:
**   chamber (ware, elements, kiln furniture, brick hot face) <- heater power
**   wall    (insulating brick)   <- chamber via k12, -> room via a*dT + b*dT^2 (convection + radiation, lumped)
** plus a thermocouple that lags the chamber (ceramic sheath) with time constant tc_tau_s.
**
** The defaults are a guess at an old ~6.7 kW 18" kiln (240 V x 28 A), NOT fitted to the real Gare 1818:
**   full power reaches ~1390 C steady state; about 0.25 h to 200 C, 1.6 h to 600 C, 3.6 h to 1000 C, 5.4 h to 1200 C;
**   holding 1000 C needs ~61% duty, 1200 C ~80%.
** Fit these to the first real (empty) firing log before trusting absolute numbers: the controller behaviour
** (sequencing, safety trips, contactor cycling) is what the simulation is for.
*/
#ifndef KILN_MODEL_H
#define KILN_MODEL_H

struct KilnModelParams {
  double element_w   = 240.0*28.0;  // full element power, W
  double c_chamber   = 15e3;        // J/K
  double c_wall      = 60e3;        // J/K
  double k12         = 40.0;        // W/K chamber -> wall
  double loss_a      = 2.0;         // W/K wall -> room (linear)
  double loss_b      = 0.003;       // W/K^2 wall -> room (quadratic: radiation-like growth)
  double tc_tau_s    = 30.0;        // thermocouple lag
  double ambient_c   = 20.0;
};

struct KilnModel {
  KilnModelParams p;
  double chamber_c, wall_c, tc_c;

  explicit KilnModel(const KilnModelParams &params) : p(params), chamber_c(params.ambient_c), wall_c(params.ambient_c), tc_c(params.ambient_c) {}

  // Advance dt seconds with heater power power_w. tc_in_kiln=false: the thermocouple has fallen out (reads the room).
  void step(double dt, double power_w, bool tc_in_kiln = true){
    double q12 = p.k12*(chamber_c - wall_c);
    double d = wall_c - p.ambient_c;
    double loss = p.loss_a*d + p.loss_b*d*d;
    chamber_c += (power_w - q12)*dt/p.c_chamber;
    wall_c    += (q12 - loss)*dt/p.c_wall;
    double sensed = tc_in_kiln ? chamber_c : p.ambient_c;
    tc_c += (sensed - tc_c)*dt/p.tc_tau_s;
  }
};

#endif

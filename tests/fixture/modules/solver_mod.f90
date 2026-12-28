module solver_mod
  use, intrinsic :: iso_fortran_env, only: real64
  implicit none
  private
  public :: run_solver, initialize_solver, t, nstep
  real(real64), save :: t = 0.0_real64
  integer, save :: nstep = 0
  type :: state_t
    real(real64) :: q(3)
    integer :: iter
  end type state_t
  type(state_t), save :: state
  interface initialize_solver
    module procedure set_initial
  end interface initialize_solver
contains
  subroutine run_solver()
    use precision_mod, only: zero
    use io_mod, only: write_restart
    real(real64) :: local_dt
    call advance_one_step(local_dt)
    t = t + local_dt
    nstep = nstep + 1
    state%q = state%q + local_dt + zero
    if (mod(nstep, 10) == 0) call write_restart()
  end subroutine run_solver
  subroutine advance_one_step(dt)
    real(real64), intent(out) :: dt
    dt = compute_dt()
    write (*, *) 'advance', t, nstep
  end subroutine advance_one_step
  real(real64) function compute_dt() result(r)
    include 'consts.inc'
    r = base_dt
  end function compute_dt
  subroutine set_initial()
    t = 0.0_real64
    nstep = 0
    state%q = 0.0_real64
    state%iter = 0
  end subroutine set_initial
end module solver_mod

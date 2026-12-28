program main
  use solver_mod, only: run_solver, initialize_solver, t, nstep
  implicit none
  call initialize_solver()
  do while (t < 1.0d0)
    call run_solver()
  end do
  call report_state()
contains
  subroutine report_state()
    use solver_mod, only: t, nstep
    write (*, *) 'done', t, nstep
  end subroutine report_state
end program main

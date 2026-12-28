module io_mod
  use, intrinsic :: iso_fortran_env, only: int32
  implicit none
  private
  public :: write_restart
  integer(int32), save :: restart_count = 0
contains
  subroutine write_restart()
    restart_count = restart_count + 1
    open (unit=91, file='restart.dat', status='replace')
    write (91, *) restart_count
    close (91)
  end subroutine write_restart
end module io_mod
